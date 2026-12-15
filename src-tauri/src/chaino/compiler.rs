//! Stage-1 .sf -> .sfc compiler bridge using embedded or system Python + sofia-script/1-bytecode/run.py.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use serde::{Deserialize, Serialize};

#[cfg(windows)]
use std::os::windows::process::CommandExt;

#[cfg(windows)]
const CREATE_NO_WINDOW: u32 = 0x08000000;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Diagnostic {
    pub file: String,
    pub line: usize,
    pub severity: String,
    pub message: String,
}

#[derive(Debug, Clone)]
pub struct CompiledSfc {
    pub bytes: Vec<u8>,
    pub sfc_ver: u16,
    pub host_api_hash: u32,
    pub sfc_path: PathBuf,
    pub warnings: Vec<Diagnostic>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CompileFailure {
    pub message: String,
    pub stderr: String,
    pub diagnostics: Vec<Diagnostic>,
}

pub fn parse_sfc_header(sfc_bytes: &[u8]) -> Result<(u16, u32), String> {
    if sfc_bytes.len() < 20 || &sfc_bytes[..4] != b"\x1bSfc" {
        return Err("컴파일 결과가 올바른 SofiaScript .sfc 바이트코드 파일이 아닙니다.".into());
    }
    let ver = u16::from_le_bytes([sfc_bytes[4], sfc_bytes[5]]);
    let host_hash = u32::from_le_bytes([sfc_bytes[8], sfc_bytes[9], sfc_bytes[10], sfc_bytes[11]]);
    Ok((ver, host_hash))
}

/// Parses compiler stderr lines matching:
///   `main.sf:12: message`
///   `warning: util/text.sf:3: message`
///   `C:\path\main.sf:3: message`
pub fn parse_diagnostics(stderr: &str, root_dir: &Path, lib_dir: Option<&Path>) -> Vec<Diagnostic> {
    let mut out = Vec::new();
    for raw in stderr.lines() {
        let mut s = raw.trim();
        let severity = if let Some(rest) = s.strip_prefix("warning: ") {
            s = rest;
            "warning"
        } else {
            "error"
        };

        // Find `.sf:` followed by digits and `: `
        let Some(sf_pos) = s.find(".sf:") else {
            continue;
        };
        let file_part = &s[..sf_pos + 3];
        let after_sf = &s[sf_pos + 4..];
        let Some(colon_pos) = after_sf.find(": ") else {
            continue;
        };
        let line_str = &after_sf[..colon_pos];
        let Ok(line_num) = line_str.parse::<usize>() else {
            continue;
        };
        let message = after_sf[colon_pos + 2..].to_string();

        let p = Path::new(file_part);
        let full = if p.is_absolute() {
            p.to_path_buf()
        } else {
            let local = root_dir.join(p);
            if local.is_file() {
                local
            } else if let Some(ld) = lib_dir {
                let norm = file_part.replace('\\', "/");
                if let Some(rest) = norm.strip_prefix("lib/") {
                    let mounted = ld.join(rest);
                    if mounted.is_file() {
                        mounted
                    } else {
                        local
                    }
                } else {
                    local
                }
            } else {
                local
            }
        };
        out.push(Diagnostic {
            file: full.to_string_lossy().into_owned(),
            line: line_num.max(1),
            severity: severity.into(),
            message,
        });
    }
    out
}

pub fn compile_sf(
    sf_path: &Path,
    hostlist_text: &str,
    python_exe: &str,
    compiler_py: &Path,
    lib_dir: Option<&Path>,
) -> Result<CompiledSfc, CompileFailure> {
    compile_sf_with_api(sf_path, hostlist_text, python_exe, compiler_py, lib_dir, None)
}

pub fn compile_sf_with_api(
    sf_path: &Path,
    hostlist_text: &str,
    python_exe: &str,
    compiler_py: &Path,
    lib_dir: Option<&Path>,
    device_api: Option<&str>,
) -> Result<CompiledSfc, CompileFailure> {
    if !sf_path.is_file() {
        return Err(CompileFailure {
            message: format!("소스 파일을 찾을 수 없습니다: {}", sf_path.display()),
            stderr: String::new(),
            diagnostics: Vec::new(),
        });
    }
    if !compiler_py.is_file() {
        return Err(CompileFailure {
            message: format!("Sofia 바이트코드 컴파일러를 찾을 수 없습니다: {}", compiler_py.display()),
            stderr: String::new(),
            diagnostics: Vec::new(),
        });
    }

    let sf_abs = fs::canonicalize(sf_path).unwrap_or_else(|_| sf_path.to_path_buf());
    // Strip Windows extended-length prefix \\?\ so Python handles relative paths cleanly
    let sf_clean = strip_unc_prefix(&sf_abs);
    let root = sf_clean.parent().unwrap_or_else(|| Path::new("."));
    let build_dir = root.join("build");
    fs::create_dir_all(&build_dir).map_err(|e| CompileFailure {
        message: format!("build 폴더 생성 실패: {}", e),
        stderr: String::new(),
        diagnostics: Vec::new(),
    })?;

    let stem = sf_clean
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "main".into());
    let sfc_path = build_dir.join(format!("{}.sfc", stem));
    let hl_path = build_dir.join("chaino.hostlist");
    fs::write(&hl_path, hostlist_text.as_bytes()).map_err(|e| CompileFailure {
        message: format!("hostlist 저장 실패: {}", e),
        stderr: String::new(),
        diagnostics: Vec::new(),
    })?;

    let mut cmd = Command::new(python_exe);
    cmd.args(["-X", "utf8"]);
    let adapter = lib_dir
        .and_then(Path::parent)
        .map(|p| p.join("chaino_compile.py"))
        .filter(|p| p.is_file());
    if let Some(ref ad) = adapter {
        cmd.arg(strip_unc_prefix(ad));
    }
    cmd.arg(compiler_py)
        .arg("--host-list")
        .arg(&hl_path);
    if adapter.is_some() {
        if let Some(api) = device_api.filter(|s| !s.trim().is_empty()) {
            cmd.arg("--device-api").arg(api);
        }
    }
    if let Some(ld) = lib_dir {
        if ld.is_dir() {
            cmd.arg("--lib-dir").arg(strip_unc_prefix(ld));
        }
    }
    cmd.arg("--save")
        .arg(&sfc_path)
        .arg(&sf_clean)
        .current_dir(root)
        .env("PYTHONIOENCODING", "utf-8")
        .env("PYTHONUTF8", "1");
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);

    let output = cmd.output().map_err(|e| CompileFailure {
        message: format!("Python 컴파일러 실행 실패 ({}): {}", python_exe, e),
        stderr: String::new(),
        diagnostics: Vec::new(),
    })?;

    let mut stderr = String::from_utf8_lossy(&output.stderr).into_owned();
    let diagnostics = parse_diagnostics(&stderr, root, lib_dir);

    if !output.status.success() {
        if let Ok(src_text) = fs::read_to_string(&sf_clean) {
            if src_text.lines().any(|l| l.trim_start().starts_with("import rp2040")) {
                stderr.push_str(
                    "\n힌트: 'import rp2040' 모듈은 'rpp' / 'hana' 모듈로 개편되었습니다. 'import chaino as ch', 'import hana', 'let board = hana.Hana()' (또는 'import rpp', 'rpp.Rp2040()')를 사용해 주세요.\n",
                );
            }
        }
        return Err(CompileFailure {
            message: format!(
                "컴파일 실패 (exit {})",
                output.status.code().unwrap_or(1)
            ),
            stderr,
            diagnostics,
        });
    }

    let bytes = fs::read(&sfc_path).map_err(|e| CompileFailure {
        message: format!(".sfc 읽기 실패: {}", e),
        stderr: stderr.clone(),
        diagnostics: diagnostics.clone(),
    })?;
    let (sfc_ver, host_api_hash) = parse_sfc_header(&bytes).map_err(|e| CompileFailure {
        message: e,
        stderr: stderr.clone(),
        diagnostics: diagnostics.clone(),
    })?;

    Ok(CompiledSfc {
        bytes,
        sfc_ver,
        host_api_hash,
        sfc_path,
        warnings: diagnostics,
    })
}

pub fn build_custom_firmware(
    project_dir: &Path,
    hostlist_txt: &Path,
    python_exe: &str,
    compiler_py: &Path,
    lib_dir: &Path,
) -> Result<String, CompileFailure> {
    let init_sf = project_dir.join("init.sf");
    if !init_sf.is_file() {
        return Err(CompileFailure {
            message: format!("프로젝트 루트에 init.sf가 없습니다: {}", init_sf.display()),
            stderr: String::new(),
            diagnostics: Vec::new(),
        });
    }
    let adapter = lib_dir
        .parent()
        .map(|p| p.join("chaino_compile.py"))
        .filter(|p| p.is_file())
        .ok_or_else(|| CompileFailure {
            message: "chaino_compile.py를 찾을 수 없습니다.".into(),
            stderr: String::new(),
            diagnostics: Vec::new(),
        })?;
    let init_abs = fs::canonicalize(&init_sf).unwrap_or(init_sf);
    let init_clean = strip_unc_prefix(&init_abs);
    let root = init_clean.parent().unwrap_or(project_dir);

    let mut cmd = Command::new(python_exe);
    cmd.args(["-X", "utf8"])
        .arg(strip_unc_prefix(&adapter))
        .arg(compiler_py)
        .arg("--host-list")
        .arg(strip_unc_prefix(hostlist_txt));
    if lib_dir.is_dir() {
        cmd.arg("--lib-dir").arg(strip_unc_prefix(lib_dir));
    }
    cmd.arg("--firmware")
        .arg(&init_clean)
        .current_dir(root)
        .env("PYTHONIOENCODING", "utf-8")
        .env("PYTHONUTF8", "1");
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x08000000);
    }

    let output = cmd.output().map_err(|e| CompileFailure {
        message: format!("Custom Firmware 빌드 실행 실패 ({}): {}", python_exe, e),
        stderr: String::new(),
        diagnostics: Vec::new(),
    })?;
    let stdout = String::from_utf8_lossy(&output.stdout).trim().to_string();
    let stderr = String::from_utf8_lossy(&output.stderr).into_owned();
    let diagnostics = parse_diagnostics(&stderr, root, Some(&init_clean));
    if !output.status.success() {
        return Err(CompileFailure {
            message: format!(
                "Custom Firmware 빌드 실패 (exit {})",
                output.status.code().unwrap_or(1)
            ),
            stderr,
            diagnostics,
        });
    }
    Ok(stdout)
}

pub fn strip_unc_prefix(p: &Path) -> PathBuf {
    let s = p.to_string_lossy();
    if let Some(stripped) = s.strip_prefix(r"\\?\") {
        PathBuf::from(stripped)
    } else {
        p.to_path_buf()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_compiler_diagnostics() {
        let stderr = "main.sf:12: undefined variable 'foo'\nwarning: util/led.sf:4: unused variable 'x'\n";
        let root = Path::new("C:\\proj");
        let diags = parse_diagnostics(stderr, root, None);
        assert_eq!(diags.len(), 2);
        assert_eq!(diags[0].line, 12);
        assert_eq!(diags[0].severity, "error");
        assert_eq!(diags[0].message, "undefined variable 'foo'");
        assert_eq!(diags[1].line, 4);
        assert_eq!(diags[1].severity, "warning");
    }
}

//! Workspace file tree, file CRUD, new Chaino project creation, and built-in Chaino examples.

use std::fs;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use super::compiler::strip_unc_prefix;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct FileEntry {
    pub name: String,
    pub path: String,
    pub rel_path: String,
    pub is_dir: bool,
    pub generated: bool,
    pub children: Vec<FileEntry>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ExampleInfo {
    pub id: String,
    pub category: String,
    pub category_label: String,
    pub title: String,
    pub description: String,
    pub dir: String,
    pub main_sf: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ManualInfo {
    pub id: String,
    pub label: String,
    pub title: String,
    pub path: String,
}

const IGNORED_DIRS: &[&str] = &[".git", "node_modules", "target", "__pycache__", ".vscode"];

pub fn read_tree(root: &Path) -> Result<Vec<FileEntry>, String> {
    if !root.is_dir() {
        return Err(format!("폴더가 존재하지 않습니다: {}", root.display()));
    }
    let clean_root = strip_unc_prefix(&fs::canonicalize(root).unwrap_or_else(|_| root.to_path_buf()));
    read_dir_recursive(&clean_root, &clean_root, false, 0)
}

fn read_dir_recursive(
    root: &Path,
    dir: &Path,
    in_build: bool,
    depth: usize,
) -> Result<Vec<FileEntry>, String> {
    if depth > 8 {
        return Ok(Vec::new());
    }
    let mut entries = Vec::new();
    let rd = fs::read_dir(dir).map_err(|e| format!("폴더 읽기 실패: {}", e))?;
    for item in rd.flatten() {
        let name = item.file_name().to_string_lossy().into_owned();
        if IGNORED_DIRS.contains(&name.as_str()) {
            continue;
        }
        let path = item.path();
        let is_dir = path.is_dir();
        let generated = in_build || name == "build" || name.ends_with(".sfc") || name.ends_with(".hostlist");
        let rel_path = path
            .strip_prefix(root)
            .unwrap_or(&path)
            .to_string_lossy()
            .replace('\\', "/");

        let children = if is_dir {
            read_dir_recursive(root, &path, generated, depth + 1).unwrap_or_default()
        } else {
            Vec::new()
        };

        entries.push(FileEntry {
            name,
            path: path.to_string_lossy().into_owned(),
            rel_path,
            is_dir,
            generated,
            children,
        });
    }

    entries.sort_by(|a, b| {
        let ag = if a.generated { 1 } else { 0 };
        let bg = if b.generated { 1 } else { 0 };
        let ad = if a.is_dir { 0 } else { 1 };
        let bd = if b.is_dir { 0 } else { 1 };
        (ag, ad, a.name.to_lowercase()).cmp(&(bg, bd, b.name.to_lowercase()))
    });

    Ok(entries)
}

pub fn create_chaino_project(parent_dir: &Path, name: &str) -> Result<PathBuf, String> {
    let trimmed = name.trim();
    if trimmed.is_empty()
        || trimmed.contains('/')
        || trimmed.contains('\\')
        || trimmed.contains("..")
    {
        return Err("프로젝트 이름이 올바르지 않습니다.".into());
    }
    let proj_dir = parent_dir.join(trimmed);
    if proj_dir.exists() {
        return Err(format!("이미 존재하는 폴더입니다: {}", proj_dir.display()));
    }
    fs::create_dir_all(&proj_dir).map_err(|e| format!("폴더 생성 실패: {}", e))?;

    fs::write(proj_dir.join("init.sf"), "const HOST = 'chaino'\n")
        .map_err(|e| format!("init.sf 생성 실패: {}", e))?;

    let main_src = format!(
        "-- Chaino 프로젝트: {}\nimport chaino (Hana)\n\nlet board = Hana()\nprint('{} started on {{board.who()}}!')\n\nlet led = board.Pin(15).setOutput()\nwhile true do\n    led.write(true)\n    sleep(500)\n    led.write(false)\n    sleep(500)\nend\n",
        trimmed, trimmed
    );
    fs::write(proj_dir.join("main.sf"), main_src)
        .map_err(|e| format!("main.sf 생성 실패: {}", e))?;

    Ok(proj_dir)
}

fn category_display_label(cat: &str) -> String {
    match cat.to_lowercase().as_str() {
        "chaino" => "Chaino".into(),
        "rpp" => "RPP".into(),
        "hana" => "Hana".into(),
        "oled" => "Oled".into(),
        "pico" => "Pico".into(),
        "chain" => "Chain".into(),
        other => {
            let mut chars = other.chars();
            match chars.next() {
                Some(first) => format!("{}{}", first.to_uppercase(), chars.as_str()),
                None => "기본".into(),
            }
        }
    }
}

fn category_sort_order(cat: &str) -> (u8, &str) {
    match cat {
        "chaino" => (0, cat),
        "rpp" => (1, cat),
        "hana" => (2, cat),
        "oled" => (3, cat),
        _ => (4, cat),
    }
}

fn read_example_entry(dir: &Path, category: &str) -> Option<ExampleInfo> {
    let main_sf = dir.join("main.sf");
    if !main_sf.is_file() {
        return None;
    }
    let id = dir.file_name()?.to_string_lossy().into_owned();
    let first_line = fs::read_to_string(&main_sf)
        .ok()
        .and_then(|s| s.lines().next().map(|l| l.trim().to_string()))
        .unwrap_or_default();
    let desc = first_line
        .strip_prefix("--")
        .map(str::trim)
        .unwrap_or(&id)
        .to_string();
    Some(ExampleInfo {
        title: id.clone(),
        id,
        category: category.to_string(),
        category_label: category_display_label(category),
        description: desc,
        dir: dir.to_string_lossy().into_owned(),
        main_sf: main_sf.to_string_lossy().into_owned(),
    })
}

pub fn list_examples(examples_dir: &Path) -> Vec<ExampleInfo> {
    let mut list = Vec::new();
    let Ok(rd) = fs::read_dir(examples_dir) else {
        return list;
    };
    for item in rd.flatten() {
        let p = item.path();
        if !p.is_dir() {
            continue;
        }
        if let Some(ex) = read_example_entry(&p, "hana") {
            list.push(ex);
            continue;
        }
        let cat = item.file_name().to_string_lossy().into_owned();
        if let Ok(sub_rd) = fs::read_dir(&p) {
            for sub in sub_rd.flatten() {
                let sp = sub.path();
                if sp.is_dir() {
                    if let Some(ex) = read_example_entry(&sp, &cat) {
                        list.push(ex);
                    }
                }
            }
        }
    }
    list.sort_by(|a, b| {
        (category_sort_order(&a.category), a.id.as_str())
            .cmp(&(category_sort_order(&b.category), b.id.as_str()))
    });
    list
}

pub fn list_manuals(docs_dir: &Path) -> Vec<ManualInfo> {
    let mut out = Vec::new();
    let known = [
        ("chaino", "Chaino", "Chaino API 메뉴얼", "chaino-api.md"),
        ("rpp", "RPP", "RPP API 메뉴얼", "rpp-api.md"),
        ("hana", "Hana", "Hana API 메뉴얼", "hana-api.md"),
        ("oled", "Oled", "Oled API 메뉴얼", "oled-api.md"),
    ];
    let mut seen = std::collections::HashSet::new();
    for (id, label, title, file) in known {
        let p = docs_dir.join(file);
        if p.is_file() {
            seen.insert(file.to_string());
            out.push(ManualInfo {
                id: id.into(),
                label: label.into(),
                title: title.into(),
                path: p.to_string_lossy().into_owned(),
            });
        }
    }
    if let Ok(rd) = fs::read_dir(docs_dir) {
        let mut extras = Vec::new();
        for item in rd.flatten() {
            let p = item.path();
            if !p.is_file() {
                continue;
            }
            let fname = item.file_name().to_string_lossy().into_owned();
            if seen.contains(&fname) || !fname.ends_with("-api.md") {
                continue;
            }
            let stem = fname.trim_end_matches("-api.md");
            let label = category_display_label(stem);
            extras.push(ManualInfo {
                id: stem.to_string(),
                title: format!("{} API 메뉴얼", label),
                label,
                path: p.to_string_lossy().into_owned(),
            });
        }
        extras.sort_by(|a, b| a.id.cmp(&b.id));
        out.extend(extras);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn create_chaino_project_uses_init_sf_and_unified_import() {
        let base = std::env::temp_dir().join(format!("chaino-ws-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        fs::create_dir_all(&base).unwrap();
        let proj = create_chaino_project(&base, "demo").unwrap();
        assert!(proj.join("init.sf").is_file());
        assert!(!proj.join("config.sf").exists());
        let init_txt = fs::read_to_string(proj.join("init.sf")).unwrap();
        assert!(init_txt.contains("const HOST = 'chaino'"));
        let main_txt = fs::read_to_string(proj.join("main.sf")).unwrap();
        assert!(main_txt.contains("import chaino (Hana)"));
        let _ = fs::remove_dir_all(&base);
    }
}

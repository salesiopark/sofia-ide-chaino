//! Chaino native Rust core: COBS/CRC32 protocol, USB/UF2 detection, Win32 serial, simulator, compiler bridge.

pub mod cobs;
pub mod compiler;
pub mod flash;
pub mod proto;
pub mod transport;
pub mod usbid;
pub mod workspace;

use std::env;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ChainoPaths {
    pub sofia_root: PathBuf,
    pub compiler_py: PathBuf,
    pub python_exe: String,
    pub python_is_embedded: bool,
    pub chaino_root: PathBuf,
    pub hostlist_txt: PathBuf,
    pub uf2_hana: PathBuf,
    pub uf2_oled: PathBuf,
    pub uf2_pico: PathBuf,
    pub sim_hana: PathBuf,
    pub sim_oled: PathBuf,
    pub sim_pico: PathBuf,
    pub examples_dir: PathBuf,
    pub lib_dir: PathBuf,
    pub docs_dir: PathBuf,
    pub spec_md: PathBuf,
}

impl ChainoPaths {
    pub fn discover() -> Self {
        let mut bases: Vec<PathBuf> = Vec::new();
        if let Ok(exe) = env::current_exe() {
            let mut cur = exe.parent().map(Path::to_path_buf);
            for _ in 0..7 {
                if let Some(d) = cur {
                    bases.push(d.clone());
                    cur = d.parent().map(Path::to_path_buf);
                } else {
                    break;
                }
            }
        }
        if let Ok(cwd) = env::current_dir() {
            let mut cur = Some(cwd);
            for _ in 0..6 {
                if let Some(d) = cur {
                    if !bases.contains(&d) {
                        bases.push(d.clone());
                    }
                    cur = d.parent().map(Path::to_path_buf);
                } else {
                    break;
                }
            }
        }

        let sofia_root = env::var("SOFIA_ROOT")
            .ok()
            .map(PathBuf::from)
            .or_else(|| {
                // Prefer the workspace root that actually contains sofia-script (not sofia-ide-chaino itself)
                bases
                    .iter()
                    .find(|b| b.join("sofia-script").join("1-bytecode").join("run.py").is_file())
                    .cloned()
                    .or_else(|| {
                        bases
                            .iter()
                            .find(|b| b.join("sofia-host-chaino").join("hosts").join("chaino").is_dir())
                            .cloned()
                    })
            })
            .unwrap_or_else(|| bases.first().cloned().unwrap_or_else(|| PathBuf::from(".")));

        let compiler_py = env::var("SOFIA_SCRIPT_DIR")
            .ok()
            .map(|d| PathBuf::from(d).join("1-bytecode").join("run.py"))
            .filter(|p| p.is_file())
            .or_else(|| {
                let mut search_roots = vec![sofia_root.clone()];
                for b in &bases {
                    if !search_roots.contains(b) {
                        search_roots.push(b.clone());
                    }
                }
                for r in &search_roots {
                    for cand in [
                        r.join("runtime").join("1-bytecode").join("run.py"),
                        r.join("sofia-script").join("1-bytecode").join("run.py"),
                        r.join("1-bytecode").join("run.py"),
                    ] {
                        if cand.is_file() {
                            return Some(cand);
                        }
                    }
                }
                None
            })
            .unwrap_or_else(|| sofia_root.join("sofia-script").join("1-bytecode").join("run.py"));

        let chaino_root = env::var("SOFIA_CHAINO_DIR")
            .ok()
            .map(PathBuf::from)
            .filter(|p| p.is_dir())
            .or_else(|| {
                // 1. Prefer bundled ide-chaino/sofia-host-chaino/hosts/chaino inside this repository
                for b in &bases {
                    for cand in [
                        b.join("sofia-host-chaino").join("hosts").join("chaino"),
                        b.join("chaino"),
                    ] {
                        if cand.join("hostlist.txt").is_file() || cand.join("examples").is_dir() {
                            return Some(cand);
                        }
                    }
                }
                for ide_dir in ["sofia-ide-chaino", "ide-chaino"] {
                    let ide_local = sofia_root
                        .join(ide_dir)
                        .join("sofia-host-chaino")
                        .join("hosts")
                        .join("chaino");
                    if ide_local.join("hostlist.txt").is_file() || ide_local.join("examples").is_dir() {
                        return Some(ide_local);
                    }
                }
                // 2. Fallback to runtime or legacy layouts
                for cand in [
                    sofia_root.join("runtime").join("hosts").join("chaino"),
                    sofia_root.join("hosts").join("chaino"),
                ] {
                    if cand.is_dir() {
                        return Some(cand);
                    }
                }
                None
            })
            .unwrap_or_else(|| {
                sofia_root
                    .join("sofia-ide-chaino")
                    .join("sofia-host-chaino")
                    .join("hosts")
                    .join("chaino")
            });

        let (python_exe, python_is_embedded) = discover_python(&bases, &sofia_root);

        let exe_ext = if cfg!(windows) { ".exe" } else { "" };
        let build_dir = chaino_root.join("build");

        Self {
            sofia_root,
            compiler_py,
            python_exe,
            python_is_embedded,
            hostlist_txt: chaino_root.join("hostlist.txt"),
            uf2_hana: build_dir.join("sofia-chaino-hana.uf2"),
            uf2_oled: build_dir.join("sofia-chaino-oled.uf2"),
            uf2_pico: build_dir.join("sofia-chaino-pico.uf2"),
            sim_hana: build_dir.join(format!("sim_chaino_hana{}", exe_ext)),
            sim_oled: build_dir.join(format!("sim_chaino_oled{}", exe_ext)),
            sim_pico: build_dir.join(format!("sim_chaino{}", exe_ext)),
            examples_dir: chaino_root.join("examples"),
            lib_dir: chaino_root.join("lib"),
            docs_dir: chaino_root.join("docs"),
            spec_md: chaino_root.join("docs").join("chaino모듈-명세.md"),
            chaino_root,
        }
    }
}

fn discover_python(bases: &[PathBuf], sofia_root: &Path) -> (String, bool) {
    if let Ok(p) = env::var("SOFIA_PYTHON") {
        if !p.trim().is_empty() && Path::new(&p).is_file() {
            return (p, true);
        }
    }
    // Check bundled embedded Python first (Stage 1 distribution layout)
    let mut embed_candidates = Vec::new();
    for b in bases {
        embed_candidates.push(b.join("runtime").join("python").join("python.exe"));
        embed_candidates.push(b.join("python").join("python.exe"));
        embed_candidates.push(b.join("sofia-ide-pixel").join("ide").join("runtime").join("python").join("python.exe"));
        embed_candidates.push(b.join("sofia-ide-pixel").join("ide").join("out").join("runtime").join("python").join("python.exe"));
        embed_candidates.push(b.join("sofia-ide-pixel").join("runtime").join("python").join("python.exe"));
        embed_candidates.push(b.join("sofia-ide-pixel").join("out").join("runtime").join("python").join("python.exe"));
        embed_candidates.push(
            b.join("sofia-ide")
                .join("out")
                .join("Sofia Core IDE-win32-x64")
                .join("resources")
                .join("runtime")
                .join("python")
                .join("python.exe"),
        );
    }
    embed_candidates.push(sofia_root.join("sofia-ide-pixel").join("ide").join("runtime").join("python").join("python.exe"));
    embed_candidates.push(sofia_root.join("sofia-ide-pixel").join("ide").join("out").join("runtime").join("python").join("python.exe"));
    embed_candidates.push(sofia_root.join("sofia-ide-pixel").join("runtime").join("python").join("python.exe"));
    embed_candidates.push(sofia_root.join("sofia-ide-pixel").join("out").join("runtime").join("python").join("python.exe"));
    embed_candidates.push(
        sofia_root
            .join("sofia-ide")
            .join("out")
            .join("Sofia Core IDE-win32-x64")
            .join("resources")
            .join("runtime")
            .join("python")
            .join("python.exe"),
    );

    for cand in embed_candidates {
        if cand.is_file() {
            return (cand.to_string_lossy().into_owned(), true);
        }
    }

    // Fallback to system Python
    let default_py = if cfg!(windows) { "python" } else { "python3" };
    (default_py.to_string(), false)
}

#[cfg(test)]
mod integration_tests {
    use super::*;
    use std::sync::atomic::AtomicBool;
    use std::time::Duration;

    #[test]
    fn simulator_end_to_end_hello_hostlist_compile_upload_run() {
        let paths = ChainoPaths::discover();
        if !paths.sim_hana.is_file() {
            eprintln!("Skipping simulator test (sim_chaino_hana.exe not found at {:?})", paths.sim_hana);
            return;
        }
        let example_sf = paths.examples_dir.join("hana").join("03-pwm-fade").join("main.sf");
        if !example_sf.is_file() || !paths.compiler_py.is_file() {
            eprintln!("Skipping simulator test (example or compiler missing)");
            return;
        }

        let tx = transport::SimTransport::spawn(&paths.sim_hana, None, "master")
            .expect("spawn sim_chaino_hana");
        let mut client = proto::ChainoClient::new(tx);

        // 1. HELLO
        let info = client.verify_chaino_target(None).expect("HELLO");
        assert_eq!(info.host_id.as_deref(), Some("chaino"));
        assert_eq!(info.state, "IDLE");

        // 2. GET_HOSTLIST & verify CRC32 hash matches board's host_api_hash
        let hostlist = client.get_hostlist().expect("GET_HOSTLIST");
        let hl_check = hostlist.strip_suffix('\n').unwrap_or(&hostlist);
        let hl_hash = crc32fast::hash(hl_check.as_bytes());
        assert_eq!(hl_hash, info.host_api_hash, "hostlist hash mismatch");

        // 3. Compile 01-blink/main.sf via Python compiler
        let compiled = compiler::compile_sf(
            &example_sf,
            &hostlist,
            &paths.python_exe,
            &paths.compiler_py,
            Some(&paths.lib_dir),
        )
            .expect("compile 01-blink/main.sf");
        assert_eq!(compiled.host_api_hash, info.host_api_hash);

        // 4. Upload & Run
        let slot = client
            .upload_sfc(&compiled.bytes, compiled.sfc_ver, true, None)
            .expect("upload_sfc");
        client.run_slot(slot as i8).expect("run_slot");

        // 5. Monitor until idle and capture stdout
        let stop_flag = AtomicBool::new(false);
        let mut stdout_acc = String::new();
        let outcome = client.monitor_until_idle(&stop_flag, |ev| {
            if let proto::MonitorEvent::Stdout { text, .. } = ev {
                stdout_acc.push_str(&text);
            }
        });
        assert_eq!(outcome.exit_code, 0, "stdout was: {}", stdout_acc);
        assert!(stdout_acc.contains("pwm fade done"), "expected 'pwm fade done' in stdout: {}", stdout_acc);

        // 6. Test CHAIN_SCAN on simulator
        let (nodes, _total, _trunc) = client.chain_scan().expect("chain_scan");
        let _ = nodes;
        let _ = Duration::from_millis(1);
    }

    #[test]
    fn simulator_async_stop_interrupts_infinite_loop() {
        let paths = ChainoPaths::discover();
        if !paths.sim_hana.is_file() || !paths.compiler_py.is_file() {
            return;
        }
        let tmp_dir = std::env::temp_dir().join("ide-chaino-stop-test");
        let _ = std::fs::create_dir_all(&tmp_dir);
        let sf = tmp_dir.join("loop.sf");
        std::fs::write(
            &sf,
            "import chaino as ch\nimport hana\nlet h = hana.Hana()\nprint('started')\nwhile true do\n    ch.sleep(50)\nend\n",
        )
        .unwrap();

        let tx = transport::SimTransport::spawn(&paths.sim_hana, None, "master")
            .expect("spawn sim_chaino_hana");
        let mut client = proto::ChainoClient::new(tx);
        let info = client.verify_chaino_target(None).expect("HELLO");
        let hostlist = client.get_hostlist().expect("GET_HOSTLIST");
        let compiled = compiler::compile_sf(
            &sf,
            &hostlist,
            &paths.python_exe,
            &paths.compiler_py,
            Some(&paths.lib_dir),
        )
            .expect("compile loop.sf");
        assert_eq!(compiled.host_api_hash, info.host_api_hash);
        let slot = client
            .upload_sfc(&compiled.bytes, compiled.sfc_ver, true, None)
            .expect("upload_sfc");
        client.run_slot(slot as i8).expect("run_slot");

        let stop_flag = std::sync::Arc::new(AtomicBool::new(false));
        let trigger = stop_flag.clone();
        let mut saw_started = false;
        let outcome = client.monitor_until_idle(&stop_flag, |ev| {
            if let proto::MonitorEvent::Stdout { text, .. } = ev {
                if text.contains("started") {
                    saw_started = true;
                    trigger.store(true, std::sync::atomic::Ordering::Relaxed);
                }
            }
        });
        let _ = std::fs::remove_dir_all(&tmp_dir);
        assert!(saw_started, "expected 'started' output before STOP");
        assert!(!outcome.stop_failed, "STOP confirmation failed");
        assert_eq!(outcome.exit_code, 0);
    }

    #[test]
    fn win32_non_intrusive_usb_status_smoke_test() {
        let paths = ChainoPaths::discover();
        let st = usbid::detect_chaino_status(None, &paths.uf2_hana, &paths.uf2_pico);
        assert!(!st.status.is_empty());
        assert!(!st.message.is_empty());
        assert!(st.uf2_variants.contains_key("hana"));
        assert!(st.uf2_variants.contains_key("pico"));
        let json = serde_json::to_string(&st).expect("serialize ChainoStatus");
        assert!(json.contains("\"status\""));
    }

    #[test]
    fn bundled_chaino_and_all_hana_examples_compile() {
        let paths = ChainoPaths::discover();
        assert!(
            (paths.chaino_root.to_string_lossy().contains("sofia-ide-chaino")
                || paths.chaino_root.to_string_lossy().contains("ide-chaino"))
                && paths.chaino_root.to_string_lossy().contains("sofia-host-chaino"),
            "expected bundled sofia-ide-chaino/sofia-host-chaino/hosts/chaino, got {:?}",
            paths.chaino_root
        );
        assert!(paths.compiler_py.is_file(), "missing compiler_py: {:?}", paths.compiler_py);
        assert!(paths.hostlist_txt.is_file(), "missing hostlist.txt");
        assert!(paths.uf2_hana.is_file(), "missing sofia-chaino-hana.uf2");
        assert!(paths.sim_hana.is_file(), "missing sim_chaino_hana.exe");
        assert!(paths.sim_oled.is_file(), "missing sim_chaino_oled.exe");

        let examples = workspace::list_examples(&paths.examples_dir);
        let chaino_ex: Vec<_> = examples.iter().filter(|e| e.category == "chaino").collect();
        let rpp_ex: Vec<_> = examples.iter().filter(|e| e.category == "rpp").collect();
        let hana_ex: Vec<_> = examples.iter().filter(|e| e.category == "hana").collect();
        let oled_ex: Vec<_> = examples.iter().filter(|e| e.category == "oled").collect();
        assert!(chaino_ex.len() >= 4, "expected >=4 Chaino examples, found {}", chaino_ex.len());
        assert!(rpp_ex.len() >= 2, "expected >=2 RPP examples, found {}", rpp_ex.len());
        assert!(hana_ex.len() >= 10, "expected >=10 Hana examples, found {}", hana_ex.len());
        assert!(oled_ex.len() >= 4, "expected >=4 Oled examples, found {}", oled_ex.len());
        assert!(chaino_ex.iter().all(|e| e.category_label == "Chaino"));
        assert!(rpp_ex.iter().all(|e| e.category_label == "RPP"));
        assert!(hana_ex.iter().all(|e| e.category_label == "Hana"));
        assert!(oled_ex.iter().all(|e| e.category_label == "Oled"));

        let manuals = workspace::list_manuals(&paths.docs_dir);
        assert!(manuals.iter().any(|m| m.id == "chaino"));
        assert!(manuals.iter().any(|m| m.id == "rpp"));
        assert!(manuals.iter().any(|m| m.id == "hana"));
        assert!(manuals.iter().any(|m| m.id == "oled"));

        if paths.compiler_py.is_file() {
            let hostlist = std::fs::read_to_string(&paths.hostlist_txt).unwrap();
            for ex in examples.iter() {
                let compiled = compiler::compile_sf(
                    Path::new(&ex.main_sf),
                    &hostlist,
                    &paths.python_exe,
                    &paths.compiler_py,
                    Some(&paths.lib_dir),
                )
                .unwrap_or_else(|e| panic!("failed to compile {}/{}: {} ({})", ex.category, ex.id, e.message, e.stderr));
                assert!(!compiled.bytes.is_empty(), "empty .sfc for {}", ex.id);
            }
        }
    }
}

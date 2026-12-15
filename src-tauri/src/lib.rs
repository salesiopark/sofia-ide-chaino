//! Tauri v2 backend for Sofia Chaino IDE.

pub mod chaino;

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;

use serde::{Deserialize, Serialize};
use tauri::{AppHandle, Emitter, Manager, State};

use chaino::compiler::{build_custom_firmware, compile_sf, compile_sf_with_api, Diagnostic};
use chaino::flash::{flash_uf2, FlashResult};
use chaino::proto::{
    parse_i2c_addr, validate_chain_addrs, BoardInfo, ChainNode, ChainoClient, MonitorEvent,
};
use chaino::transport::{SimTransport, Transport};
#[cfg(windows)]
use chaino::transport::Win32SerialTransport;
use chaino::usbid::{detect_chaino_status, ChainoStatus};
use chaino::workspace::{
    create_chaino_project, list_examples, list_manuals, read_tree, ExampleInfo, FileEntry,
    ManualInfo,
};
use chaino::ChainoPaths;

pub struct AppState {
    pub paths: ChainoPaths,
    pub active_stop: Mutex<Option<Arc<AtomicBool>>>,
    pub run_lock: Arc<Mutex<()>>,
}

impl AppState {
    pub fn new() -> Self {
        Self {
            paths: ChainoPaths::discover(),
            active_stop: Mutex::new(None),
            run_lock: Arc::new(Mutex::new(())),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
struct OutputPayload {
    text: String,
    stream: String, // "stdout" | "stderr" | "info"
}

#[derive(Debug, Clone, Serialize)]
struct RunStatePayload {
    running: bool,
    mode: String,
    file: String,
    exit_code: Option<i32>,
}

#[derive(Debug, Clone, Serialize)]
struct DiagnosticsPayload {
    diagnostics: Vec<Diagnostic>,
}

#[derive(Debug, Clone, Serialize)]
struct BoardStatusPayload {
    state: String,
    slot: i8,
    mem_used: u32,
    mem_peak: u32,
    message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ActionResult {
    pub ok: bool,
    pub message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ScanResult {
    pub ok: bool,
    pub board: Option<BoardInfo>,
    pub nodes: Vec<ChainNode>,
    pub total: usize,
    pub truncated: bool,
    pub message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SetAddrResult {
    pub ok: bool,
    pub target_addr: u8,
    pub new_addr: u8,
    pub new_addr_hex: String,
    pub message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CompileOnlyResult {
    pub ok: bool,
    pub message: String,
    pub sfc_size: usize,
    pub diagnostics: Vec<Diagnostic>,
    pub stderr: String,
}

fn emit_out(app: &AppHandle, text: impl Into<String>, stream: &str) {
    let _ = app.emit(
        "chaino:output",
        OutputPayload {
            text: text.into(),
            stream: stream.into(),
        },
    );
}

fn resolve_board_port(preferred: Option<&str>, paths: &ChainoPaths) -> Result<String, String> {
    if let Some(p) = preferred.map(str::trim).filter(|s| !s.is_empty()) {
        return Ok(p.to_string());
    }
    let st = detect_chaino_status(None, &paths.uf2_hana, &paths.uf2_pico);
    if st.status == "sofia" {
        if st.sofia_ports.len() > 1 {
            return Err(format!(
                "Chaino 보드가 {}대({}) 연결되어 있습니다. 대상 포트를 지정해 주세요.",
                st.sofia_ports.len(),
                st.sofia_ports.join(", ")
            ));
        }
        if let Some(p) = st.port {
            return Ok(p);
        }
    }
    if st.status == "bootsel" {
        return Err(format!(
            "RP2040이 BOOTSEL 모드({})에 있습니다. 먼저 [펌웨어 저장]으로 Chaino 펌웨어(.uf2)를 저장해 주세요.",
            st.drive.unwrap_or_default()
        ));
    }
    Err(st.message)
}

#[cfg(windows)]
fn open_serial_client(port: &str) -> Result<ChainoClient<Win32SerialTransport>, String> {
    let tx = Win32SerialTransport::open(port, 115200, 50)?;
    Ok(ChainoClient::new(tx))
}

#[tauri::command]
fn get_env_info(state: State<'_, AppState>) -> ChainoPaths {
    state.paths.clone()
}

#[tauri::command]
async fn chaino_status(
    state: State<'_, AppState>,
    port: Option<String>,
) -> Result<ChainoStatus, String> {
    let hana = state.paths.uf2_hana.clone();
    let pico = state.paths.uf2_pico.clone();
    tauri::async_runtime::spawn_blocking(move || {
        detect_chaino_status(port.as_deref(), &hana, &pico)
    })
    .await
    .map_err(|e| format!("상태 확인 실패: {}", e))
}

#[tauri::command]
async fn chaino_scan_i2c(
    state: State<'_, AppState>,
    port: Option<String>,
    sim: Option<bool>,
) -> Result<ScanResult, String> {
    let paths = state.paths.clone();
    let use_sim = sim.unwrap_or(false);
    tauri::async_runtime::spawn_blocking(move || {
        let res = (|| -> Result<ScanResult, String> {
            if use_sim {
                let tx = SimTransport::spawn(&paths.sim_hana, None, "master")?;
                let mut client = ChainoClient::new(tx);
                let info = client.verify_chaino_target(None)?;
                let (nodes, total, truncated) = client.chain_scan()?;
                let msg = if truncated {
                    format!("총 {}대 중 상위 {}대만 표시되었습니다.", total, nodes.len())
                } else {
                    String::new()
                };
                Ok(ScanResult {
                    ok: true,
                    board: Some(info),
                    nodes,
                    total,
                    truncated,
                    message: msg,
                })
            } else {
                #[cfg(windows)]
                {
                    let p = resolve_board_port(port.as_deref(), &paths)?;
                    let mut client = open_serial_client(&p)?;
                    let info = client.verify_chaino_target(Some(p))?;
                    let (nodes, total, truncated) = client.chain_scan()?;
                    let msg = if truncated {
                        format!("총 {}대 중 상위 {}대만 표시되었습니다.", total, nodes.len())
                    } else {
                        String::new()
                    };
                    Ok(ScanResult {
                        ok: true,
                        board: Some(info),
                        nodes,
                        total,
                        truncated,
                        message: msg,
                    })
                }
                #[cfg(not(windows))]
                {
                    let _ = port;
                    Err("Windows 외 플랫폼은 아직 시리얼 포트를 지원하지 않습니다.".into())
                }
            }
        })();

        match res {
            Ok(r) => r,
            Err(e) => ScanResult {
                ok: false,
                board: None,
                nodes: Vec::new(),
                total: 0,
                truncated: false,
                message: e,
            },
        }
    })
    .await
    .map_err(|e| e.to_string())
}

#[tauri::command]
async fn chaino_set_addr(
    state: State<'_, AppState>,
    port: Option<String>,
    target_addr: Option<String>,
    new_addr: String,
) -> Result<SetAddrResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let t_addr = match target_addr.as_deref().map(str::trim).filter(|s| !s.is_empty()) {
            Some(s) => match parse_i2c_addr(s) {
                Ok(v) => v,
                Err(e) => {
                    return SetAddrResult {
                        ok: false,
                        target_addr: 0,
                        new_addr: 0,
                        new_addr_hex: String::new(),
                        message: e,
                    }
                }
            },
            None => 0,
        };
        let n_addr = match parse_i2c_addr(&new_addr) {
            Ok(v) => v,
            Err(e) => {
                return SetAddrResult {
                    ok: false,
                    target_addr: t_addr,
                    new_addr: 0,
                    new_addr_hex: String::new(),
                    message: e,
                }
            }
        };
        if let Err(e) = validate_chain_addrs(t_addr, n_addr) {
            return SetAddrResult {
                ok: false,
                target_addr: t_addr,
                new_addr: n_addr,
                new_addr_hex: format!("0x{:02X}", n_addr),
                message: e,
            };
        }

        #[cfg(windows)]
        {
            let res = (|| -> Result<u8, String> {
                let p = resolve_board_port(port.as_deref(), &paths)?;
                let mut client = open_serial_client(&p)?;
                let _ = client.verify_chaino_target(Some(p))?;
                client.chain_set_addr(t_addr, n_addr)
            })();
            match res {
                Ok(saved) => SetAddrResult {
                    ok: true,
                    target_addr: t_addr,
                    new_addr: saved,
                    new_addr_hex: format!("0x{:02X}", saved),
                    message: format!("주소 0x{:02X} 저장 완료 (리셋 후 적용됩니다)", saved),
                },
                Err(e) => SetAddrResult {
                    ok: false,
                    target_addr: t_addr,
                    new_addr: n_addr,
                    new_addr_hex: format!("0x{:02X}", n_addr),
                    message: e,
                },
            }
        }
        #[cfg(not(windows))]
        {
            let _ = port;
            SetAddrResult {
                ok: false,
                target_addr: t_addr,
                new_addr: n_addr,
                new_addr_hex: format!("0x{:02X}", n_addr),
                message: "지원되지 않는 플랫폼입니다.".into(),
            }
        }
    })
    .await
    .map_err(|e| e.to_string())
}

#[tauri::command]
async fn chaino_stop(
    state: State<'_, AppState>,
    port: Option<String>,
) -> Result<ActionResult, String> {
    // 1. If an active run session owns the port/simulator, signal it to send PKT_STOP immediately.
    if let Ok(guard) = state.active_stop.lock() {
        if let Some(ref flag) = *guard {
            flag.store(true, Ordering::Relaxed);
            return Ok(ActionResult {
                ok: true,
                message: "실행 중인 세션에 STOP 신호를 전송했습니다.".into(),
            });
        }
    }

    // 2. Otherwise open the board port and send PKT_STOP directly.
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        #[cfg(windows)]
        {
            match (|| -> Result<Vec<String>, String> {
                let p = resolve_board_port(port.as_deref(), &paths)?;
                let mut client = open_serial_client(&p)?;
                let _ = client.verify_chaino_target(Some(p))?;
                client.stop()
            })() {
                Ok(warnings) if warnings.is_empty() => ActionResult {
                    ok: true,
                    message: "보드 실행이 중단되었습니다.".into(),
                },
                Ok(warnings) => ActionResult {
                    ok: true,
                    message: format!(
                        "마스터 보드는 중단되었으나 장치 정리 경고: {}",
                        warnings.join("; ")
                    ),
                },
                Err(e) => ActionResult {
                    ok: false,
                    message: e,
                },
            }
        }
        #[cfg(not(windows))]
        {
            let _ = port;
            ActionResult {
                ok: false,
                message: "지원되지 않는 플랫폼입니다.".into(),
            }
        }
    })
    .await
    .map_err(|e| e.to_string())
}

#[tauri::command]
async fn chaino_erase(
    state: State<'_, AppState>,
    port: Option<String>,
) -> Result<ActionResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        #[cfg(windows)]
        {
            match (|| -> Result<Vec<String>, String> {
                let p = resolve_board_port(port.as_deref(), &paths)?;
                let mut client = open_serial_client(&p)?;
                let _ = client.verify_chaino_target(Some(p))?;
                let warnings = client.stop()?;
                client.erase(-1)?;
                Ok(warnings)
            })() {
                Ok(warnings) if warnings.is_empty() => ActionResult {
                    ok: true,
                    message: "Flash 슬롯을 초기화했습니다.".into(),
                },
                Ok(warnings) => ActionResult {
                    ok: true,
                    message: format!("Flash 초기화 완료 (장치 정리 경고: {})", warnings.join("; ")),
                },
                Err(e) => ActionResult {
                    ok: false,
                    message: e,
                },
            }
        }
        #[cfg(not(windows))]
        {
            let _ = port;
            ActionResult {
                ok: false,
                message: "지원되지 않는 플랫폼입니다.".into(),
            }
        }
    })
    .await
    .map_err(|e| e.to_string())
}

#[tauri::command]
async fn chaino_bootsel(
    state: State<'_, AppState>,
    port: Option<String>,
) -> Result<ActionResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        #[cfg(windows)]
        {
            match (|| -> Result<(), String> {
                let p = resolve_board_port(port.as_deref(), &paths)?;
                let mut client = open_serial_client(&p)?;
                let _ = client.verify_chaino_target(Some(p))?;
                client.bootsel()
            })() {
                Ok(()) => ActionResult {
                    ok: true,
                    message: "보드를 BOOTSEL(RPI-RP2) 모드로 재부팅했습니다.".into(),
                },
                Err(e) => ActionResult {
                    ok: false,
                    message: e,
                },
            }
        }
        #[cfg(not(windows))]
        {
            let _ = port;
            ActionResult {
                ok: false,
                message: "지원되지 않는 플랫폼입니다.".into(),
            }
        }
    })
    .await
    .map_err(|e| e.to_string())
}

#[tauri::command]
async fn chaino_flash_uf2(
    state: State<'_, AppState>,
    board: Option<String>,
    uf2_path: Option<String>,
    port: Option<String>,
) -> Result<FlashResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let target_uf2 = if let Some(custom) = uf2_path.filter(|s| !s.trim().is_empty()) {
            PathBuf::from(custom)
        } else {
            match board.as_deref() {
                Some("pico") => paths.uf2_pico.clone(),
                Some("oled") => paths.uf2_oled.clone(),
                Some("hana") | None => paths.uf2_hana.clone(),
                Some(other) => return Err(format!("지원하지 않는 보드 프로필입니다: {}", other)),
            }
        };
        Ok(flash_uf2(
            &target_uf2,
            port.as_deref(),
            &paths.uf2_hana,
            &paths.uf2_pico,
        ))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn chaino_build_firmware(
    state: State<'_, AppState>,
    project_dir: String,
) -> Result<CompileOnlyResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        match build_custom_firmware(
            Path::new(&project_dir),
            &paths.hostlist_txt,
            &paths.python_exe,
            &paths.compiler_py,
            &paths.lib_dir,
        ) {
            Ok(out_path) => Ok(CompileOnlyResult {
                ok: true,
                message: format!("Custom Firmware 빌드 완료: {}", out_path),
                sfc_size: 0,
                diagnostics: Vec::new(),
                stderr: String::new(),
            }),
            Err(fail) => Ok(CompileOnlyResult {
                ok: false,
                message: fail.message,
                sfc_size: 0,
                diagnostics: fail.diagnostics,
                stderr: fail.stderr,
            }),
        }
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn chaino_compile_only(
    state: State<'_, AppState>,
    file_path: String,
) -> Result<CompileOnlyResult, String> {
    let paths = state.paths.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let hostlist = fs::read_to_string(&paths.hostlist_txt)
            .map_err(|e| format!("hostlist.txt 읽기 실패 ({}): {}", paths.hostlist_txt.display(), e))?;
        match compile_sf(
            Path::new(&file_path),
            &hostlist,
            &paths.python_exe,
            &paths.compiler_py,
            Some(&paths.lib_dir),
        ) {
            Ok(c) => Ok(CompileOnlyResult {
                ok: true,
                message: format!(
                    "컴파일 성공: {} ({} bytes, sfc v{})",
                    c.sfc_path.display(),
                    c.bytes.len(),
                    c.sfc_ver
                ),
                sfc_size: c.bytes.len(),
                diagnostics: c.warnings,
                stderr: String::new(),
            }),
            Err(fail) => Ok(CompileOnlyResult {
                ok: false,
                message: fail.message,
                sfc_size: 0,
                diagnostics: fail.diagnostics,
                stderr: fail.stderr,
            }),
        }
    })
    .await
    .map_err(|e| e.to_string())?
}

fn run_with_transport<T: Transport>(
    app: &AppHandle,
    tx: T,
    port_label: Option<String>,
    sf_path: &Path,
    paths: &ChainoPaths,
    stop_flag: &AtomicBool,
) -> Result<i32, String> {
    let mut client = ChainoClient::new(tx);

    // 1. HELLO & verify Chaino target
    let info = client.verify_chaino_target(port_label.clone())?;
    if info.state == "SLAVE" || info.role.as_deref() == Some("slave") {
        return Err("보드가 SLAVE 모드입니다. M/S 스위치를 M(마스터)으로 바꾸고 리셋해 주세요.".into());
    }
    emit_out(
        app,
        format!(
            "[chaino] 연결됨: {} (fw {}, VM 풀 {} KB, 상태: {})\n",
            info.board.as_deref().unwrap_or("rp2040"),
            info.fw_version,
            info.vm_pool_bytes / 1024,
            info.state
        ),
        "info",
    );

    // 2. GET_HOSTLIST & hash check
    let hostlist = client.get_hostlist()?;
    let hl_check = hostlist.strip_suffix('\n').unwrap_or(&hostlist);
    let hl_hash = if hl_check.is_empty() {
        0
    } else {
        crc32fast::hash(hl_check.as_bytes())
    };
    if hl_hash != info.host_api_hash {
        return Err(format!(
            "Hostlist 해시 불일치: 보드=0x{:08X}, 목록=0x{:08X}",
            info.host_api_hash, hl_hash
        ));
    }

    // 3. Compile .sf -> .sfc via Python compiler (fetch embedded custom module API if supported)
    let device_api = if hostlist.contains("moduleCall:func(") {
        client
            .module_api(None)
            .ok()
            .filter(|s| !s.trim().is_empty())
    } else {
        None
    };
    if device_api.is_some() {
        emit_out(app, "[chaino] 보드 내장 커스텀 모듈 API를 감지했습니다.\n", "info");
    }
    emit_out(
        app,
        format!("[chaino] 컴파일 중: {}\n", sf_path.display()),
        "info",
    );
    let compiled = match compile_sf_with_api(
        sf_path,
        &hostlist,
        &paths.python_exe,
        &paths.compiler_py,
        Some(&paths.lib_dir),
        device_api.as_deref(),
    ) {
        Ok(c) => {
            let _ = app.emit(
                "chaino:diagnostics",
                DiagnosticsPayload {
                    diagnostics: c.warnings.clone(),
                },
            );
            c
        }
        Err(fail) => {
            if !fail.stderr.is_empty() {
                emit_out(app, format!("{}\n", fail.stderr.trim_end()), "stderr");
            }
            let _ = app.emit(
                "chaino:diagnostics",
                DiagnosticsPayload {
                    diagnostics: fail.diagnostics,
                },
            );
            return Err(fail.message);
        }
    };

    if compiled.sfc_ver > info.sfc_format_ver {
        return Err(format!(
            "바이트코드 버전 불일치: .sfc v{} > 보드 지원 v{}",
            compiled.sfc_ver, info.sfc_format_ver
        ));
    }
    if compiled.host_api_hash != info.host_api_hash {
        return Err(format!(
            "Host API 해시 불일치: .sfc=0x{:08X}, 보드=0x{:08X}",
            compiled.host_api_hash, info.host_api_hash
        ));
    }
    if compiled.bytes.len() as u32 > info.max_loadable_sfc_bytes {
        return Err(format!(
            "바이트코드 크기 초과: {} bytes > 최대 {} bytes",
            compiled.bytes.len(),
            info.max_loadable_sfc_bytes
        ));
    }

    // 4. Upload to Flash A/B slot
    emit_out(
        app,
        format!(
            "[chaino] Flash 업로드 중 ({} bytes)...\n",
            compiled.bytes.len()
        ),
        "info",
    );
    let slot = match client.upload_sfc(&compiled.bytes, compiled.sfc_ver, true, Some(stop_flag)) {
        Ok(s) => s,
        Err(e) => {
            if !client.last_upload_cleanup_warnings.is_empty() {
                emit_out(
                    app,
                    format!(
                        "[chaino] 이전 실행 정리 경고: {} — 종료 훅과 장치 출력을 확인하세요.\n",
                        client.last_upload_cleanup_warnings.join("; ")
                    ),
                    "stderr",
                );
            }
            return Err(e);
        }
    };
    let pre_cleanup_warnings = std::mem::take(&mut client.last_upload_cleanup_warnings);
    if !pre_cleanup_warnings.is_empty() {
        emit_out(
            app,
            format!(
                "[chaino] 이전 실행 정리 경고: {} — 종료 훅과 장치 출력을 확인하세요.\n",
                pre_cleanup_warnings.join("; ")
            ),
            "stderr",
        );
    }
    let slot_name = if slot == 0 { "Slot A" } else { "Slot B" };
    emit_out(
        app,
        format!("[chaino] {} 업로드 완료 — 실행 시작 (Shift+F5로 중단)\n", slot_name),
        "info",
    );

    // 5. RUN & Monitor until IDLE
    client.run_slot(slot as i8)?;
    let outcome = client
        .monitor_until_idle(stop_flag, |ev| match ev {
            MonitorEvent::Stdout { text, is_stderr } => {
                emit_out(app, text, if is_stderr { "stderr" } else { "stdout" });
            }
            MonitorEvent::Error {
                kind,
                code,
                message,
            } => {
                let line = if code == chaino::proto::ERR_CLEANUP {
                    format!(
                        "[chaino {}] {} — 원격 슬레이브 출력이 유지되고 있을 수 있습니다.\n",
                        kind, message
                    )
                } else if code == chaino::proto::ERR_LOCAL_CLEANUP {
                    format!("[chaino {}] {} — 종료 훅과 장치 출력을 확인하세요.\n", kind, message)
                } else {
                    format!("[chaino {}] {}\n", kind, message)
                };
                emit_out(app, line, "stderr");
            }
            MonitorEvent::Status {
                state,
                slot,
                mem_used,
                mem_peak,
                message,
            } => {
                let _ = app.emit(
                    "chaino:board-status",
                    BoardStatusPayload {
                        state,
                        slot,
                        mem_used,
                        mem_peak,
                        message,
                    },
                );
            }
        })
        .merge_pre_warnings(pre_cleanup_warnings);

    Ok(outcome.exit_code)
}

#[tauri::command]
fn chaino_run_file(
    app: AppHandle,
    state: State<'_, AppState>,
    file_path: String,
    sim: bool,
    board: Option<String>,
    port: Option<String>,
) -> Result<ActionResult, String> {
    // Signal any previous run to stop
    {
        let mut guard = state.active_stop.lock().map_err(|e| e.to_string())?;
        if let Some(ref prev) = *guard {
            prev.store(true, Ordering::Relaxed);
        }
        let flag = Arc::new(AtomicBool::new(false));
        *guard = Some(flag.clone());
    }

    let stop_flag = {
        let guard = state.active_stop.lock().map_err(|e| e.to_string())?;
        guard.clone().unwrap()
    };

    let paths = state.paths.clone();
    let run_lock = state.run_lock.clone();
    let mode_str = if sim { "sim" } else { "board" }.to_string();
    let file_clone = file_path.clone();
    let app_clone = app.clone();

    thread::spawn(move || {
        // Wait for any previous run thread to finish releasing the serial port / simulator
        let _run_guard = run_lock.lock().ok();
        let _ = app_clone.emit(
            "chaino:run-state",
            RunStatePayload {
                running: true,
                mode: mode_str.clone(),
                file: file_clone.clone(),
                exit_code: None,
            },
        );

        let sf = PathBuf::from(&file_clone);
        let result: Result<i32, String> = if sim {
            let exe_res: Result<&PathBuf, String> = match board.as_deref() {
                Some("pico") => Ok(&paths.sim_pico),
                Some("oled") => Ok(&paths.sim_oled),
                Some("hana") | None => Ok(&paths.sim_hana),
                Some(other) => Err(format!("지원하지 않는 시뮬레이터 보드 프로필입니다: {}", other)),
            };
            match exe_res {
                Err(e) => Err(e),
                Ok(exe) => {
                    emit_out(
                        &app_clone,
                        format!("[chaino-sim] 시뮬레이터 시작 ({})...\n", exe.file_name().unwrap_or_default().to_string_lossy()),
                        "info",
                    );
                    match SimTransport::spawn(exe, None, "master") {
                        Ok(tx) => run_with_transport(&app_clone, tx, None, &sf, &paths, &stop_flag),
                        Err(e) => Err(e),
                    }
                }
            }
        } else {
            #[cfg(windows)]
            {
                match resolve_board_port(port.as_deref(), &paths) {
                    Ok(p) => match Win32SerialTransport::open(&p, 115200, 50) {
                        Ok(tx) => {
                            run_with_transport(&app_clone, tx, Some(p), &sf, &paths, &stop_flag)
                        }
                        Err(e) => Err(e),
                    },
                    Err(e) => Err(e),
                }
            }
            #[cfg(not(windows))]
            {
                let _ = port;
                Err("Windows 외 플랫폼에서는 시리얼 실행이 아직 구현되지 않았습니다.".into())
            }
        };

        let exit_code = match result {
            Ok(code) => {
                if code == 0 {
                    emit_out(&app_clone, "[chaino] 실행 종료 (정상)\n", "info");
                } else if code == 3 {
                    emit_out(
                        &app_clone,
                        "[chaino] 종료됨 (장치 또는 종료 훅 정리 경고)\n",
                        "stderr",
                    );
                } else {
                    emit_out(
                        &app_clone,
                        format!("[chaino] 실행 종료 (코드 {})\n", code),
                        "stderr",
                    );
                }
                code
            }
            Err(err) => {
                emit_out(&app_clone, format!("[chaino] 오류: {}\n", err), "stderr");
                1
            }
        };

        if let Ok(mut guard) = app_clone.state::<AppState>().active_stop.lock() {
            if guard.as_ref().map_or(false, |f| Arc::ptr_eq(f, &stop_flag)) {
                *guard = None;
            }
        }
        let _ = app_clone.emit(
            "chaino:run-state",
            RunStatePayload {
                running: false,
                mode: mode_str,
                file: file_clone,
                exit_code: Some(exit_code),
            },
        );
    });

    Ok(ActionResult {
        ok: true,
        message: "실행을 시작했습니다.".into(),
    })
}

#[tauri::command]
fn chaino_clear_active_run(state: State<'_, AppState>) {
    if let Ok(mut guard) = state.active_stop.lock() {
        *guard = None;
    }
}

// ---------------- Workspace Commands ----------------

#[tauri::command]
fn ws_read_tree(root: String) -> Result<Vec<FileEntry>, String> {
    read_tree(Path::new(&root))
}

#[tauri::command]
fn ws_read_file(path: String) -> Result<String, String> {
    fs::read_to_string(&path).map_err(|e| format!("파일 읽기 실패 ({}): {}", path, e))
}

#[tauri::command]
fn ws_write_file(path: String, content: String) -> Result<(), String> {
    if let Some(parent) = Path::new(&path).parent() {
        fs::create_dir_all(parent).map_err(|e| format!("폴더 생성 실패: {}", e))?;
    }
    fs::write(&path, content.as_bytes()).map_err(|e| format!("파일 저장 실패 ({}): {}", path, e))
}

#[tauri::command]
fn ws_create_file(path: String, content: Option<String>) -> Result<(), String> {
    let p = Path::new(&path);
    if p.exists() {
        return Err(format!("이미 존재하는 파일입니다: {}", path));
    }
    if let Some(parent) = p.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("폴더 생성 실패: {}", e))?;
    }
    fs::write(p, content.unwrap_or_default().as_bytes())
        .map_err(|e| format!("파일 생성 실패: {}", e))
}

#[tauri::command]
fn ws_create_dir(path: String) -> Result<(), String> {
    fs::create_dir_all(&path).map_err(|e| format!("폴더 생성 실패: {}", e))
}

#[tauri::command]
fn ws_delete_path(path: String) -> Result<(), String> {
    let p = Path::new(&path);
    if p.is_dir() {
        fs::remove_dir_all(p).map_err(|e| format!("폴더 삭제 실패: {}", e))
    } else {
        fs::remove_file(p).map_err(|e| format!("파일 삭제 실패: {}", e))
    }
}

#[tauri::command]
fn ws_rename_path(old_path: String, new_path: String) -> Result<(), String> {
    fs::rename(&old_path, &new_path).map_err(|e| format!("이름 변경 실패: {}", e))
}

#[tauri::command]
fn ws_create_project(parent_dir: String, name: String) -> Result<String, String> {
    let dir = create_chaino_project(Path::new(&parent_dir), &name)?;
    Ok(dir.to_string_lossy().into_owned())
}

#[tauri::command]
fn ws_list_examples(state: State<'_, AppState>) -> Vec<ExampleInfo> {
    list_examples(&state.paths.examples_dir)
}

#[tauri::command]
fn ws_list_manuals(state: State<'_, AppState>) -> Vec<ManualInfo> {
    list_manuals(&state.paths.docs_dir)
}

#[tauri::command]
fn ws_read_chaino_spec(state: State<'_, AppState>) -> Result<String, String> {
    fs::read_to_string(&state.paths.spec_md)
        .map_err(|e| format!("명세 읽기 실패: {}", e))
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(AppState::new())
        .invoke_handler(tauri::generate_handler![
            get_env_info,
            chaino_status,
            chaino_scan_i2c,
            chaino_set_addr,
            chaino_stop,
            chaino_erase,
            chaino_bootsel,
            chaino_flash_uf2,
            chaino_build_firmware,
            chaino_compile_only,
            chaino_run_file,
            chaino_clear_active_run,
            ws_read_tree,
            ws_read_file,
            ws_write_file,
            ws_create_file,
            ws_create_dir,
            ws_delete_path,
            ws_rename_path,
            ws_create_project,
            ws_list_examples,
            ws_list_manuals,
            ws_read_chaino_spec,
        ])
        .run(tauri::generate_context!())
        .expect("error while running Sofia Chaino IDE");
}

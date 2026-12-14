//! Safe RP2040 UF2 firmware flashing (auto-reboots Sofia CDC -> BOOTSEL, rejects RP2350/ambiguous drives).

use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::Path;
use std::thread;
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use super::proto::{BoardInfo, ChainoClient};
use super::transport::Win32SerialTransport;
use super::usbid::{detect_chaino_status, find_bootsel_drives, probe_sofia_port_ex, scan_uf2_drives};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct FlashResult {
    pub ok: bool,
    pub stage: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub drive: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub port: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub uf2_size: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub info: Option<BoardInfo>,
    pub message: String,
}

fn fail(stage: &str, message: String) -> FlashResult {
    FlashResult {
        ok: false,
        stage: stage.into(),
        drive: None,
        port: None,
        uf2_size: None,
        info: None,
        message,
    }
}

pub fn flash_uf2(
    uf2_file: &Path,
    preferred_port: Option<&str>,
    hana_uf2: &Path,
    pico_uf2: &Path,
) -> FlashResult {
    if !uf2_file.is_file() {
        return fail(
            "no_uf2",
            format!("펌웨어 파일이 없습니다: {}", uf2_file.display()),
        );
    }

    let all_uf2 = scan_uf2_drives();
    let mut bootsel: Vec<_> = all_uf2.iter().filter(|d| d.is_rp2040).cloned().collect();
    let rp2350_drives: Vec<_> = all_uf2
        .iter()
        .filter(|d| d.family == "rp2350")
        .cloned()
        .collect();

    let mut expected_board_id: Option<String> = None;
    let mut target_drive: Option<String> = None;

    if preferred_port.is_some() || bootsel.is_empty() {
        let st = detect_chaino_status(preferred_port, hana_uf2, pico_uf2);
        let pref_match = preferred_port.map_or(true, |p| {
            st.port
                .as_deref()
                .map_or(false, |sp| sp.eq_ignore_ascii_case(p.trim()))
        });

        if st.status == "sofia" && pref_match {
            let port = st.port.clone().unwrap_or_default();
            expected_board_id = st.info.as_ref().map(|i| i.board_id.clone());
            let before_drives: HashSet<String> = bootsel.iter().map(|d| d.drive.clone()).collect();

            #[cfg(windows)]
            let rebooted = {
                match Win32SerialTransport::open(&port, 115200, 50) {
                    Ok(tx) => {
                        let mut client = ChainoClient::new(tx);
                        match client.hello(true, Some(port.clone())) {
                            Ok(live) => {
                                if let Some(ref hid) = live.host_id {
                                    if hid != "chaino" && hid != "rp2040" {
                                        return fail(
                                            "wrong_board",
                                            format!(
                                                "포트 {}는 Chaino RP2040이 아닌 {} 보드입니다.",
                                                port, hid
                                            ),
                                        );
                                    }
                                }
                                expected_board_id = Some(live.board_id.clone());
                                let _ = client.bootsel();
                                true
                            }
                            Err(e) => {
                                if preferred_port.is_some() {
                                    return fail(
                                        "port_error",
                                        format!("포트({}) BOOTSEL 재부팅 실패: {}", port, e),
                                    );
                                }
                                false
                            }
                        }
                    }
                    Err(e) => {
                        if preferred_port.is_some() {
                            return fail(
                                "port_error",
                                format!("포트({}) 열기 실패: {}", port, e),
                            );
                        }
                        false
                    }
                }
            };
            #[cfg(not(windows))]
            let rebooted = false;

            if rebooted {
                let deadline = Instant::now() + Duration::from_secs(8);
                while Instant::now() < deadline {
                    let now_bootsel = find_bootsel_drives();
                    let new_drives: Vec<_> = now_bootsel
                        .iter()
                        .filter(|d| !before_drives.contains(&d.drive))
                        .cloned()
                        .collect();
                    if new_drives.len() == 1 {
                        target_drive = Some(new_drives[0].drive.clone());
                        bootsel = new_drives;
                        break;
                    }
                    if new_drives.len() > 1 {
                        let drvs = new_drives
                            .iter()
                            .map(|d| d.drive.as_str())
                            .collect::<Vec<_>>()
                            .join(", ");
                        return fail(
                            "ambiguous_bootsel",
                            format!(
                                "새 RP2040 BOOTSEL 드라이브가 여러 개({}) 감지되어 안전을 위해 중단했습니다.",
                                drvs
                            ),
                        );
                    }
                    if before_drives.is_empty() && now_bootsel.len() == 1 {
                        target_drive = Some(now_bootsel[0].drive.clone());
                        bootsel = now_bootsel;
                        break;
                    }
                    thread::sleep(Duration::from_millis(250));
                }
                if target_drive.is_none() {
                    return fail(
                        "need_bootsel",
                        format!(
                            "{} 보드의 새 RP2040 BOOTSEL 드라이브를 확인하지 못했습니다.",
                            port
                        ),
                    );
                }
            }
        } else if let Some(pref) = preferred_port {
            return fail(
                "port_not_sofia",
                format!(
                    "지정한 포트({})에서 Sofia RP2040 응답을 확인하지 못했습니다.",
                    pref
                ),
            );
        }
    }

    let drive = match target_drive {
        Some(d) => d,
        None => {
            if bootsel.is_empty() {
                if !rp2350_drives.is_empty() {
                    let drvs = rp2350_drives
                        .iter()
                        .map(|d| d.drive.as_str())
                        .collect::<Vec<_>>()
                        .join(", ");
                    return fail(
                        "wrong_board",
                        format!(
                            "RP2350 BOOTSEL 드라이브({})가 감지되었습니다.\nChaino RP2040 전용 펌웨어는 RP2350에 저장할 수 없습니다.",
                            drvs
                        ),
                    );
                }
                return fail(
                    "need_bootsel",
                    "RP2040 BOOTSEL 드라이브(RPI-RP2)를 찾지 못했습니다.\n1) BOOTSEL 버튼을 누른 채 USB 케이블을 연결해 주세요.\n2) RPI-RP2 드라이브가 나타나면 다시 [펌웨어 저장]을 눌러 주세요.".into(),
                );
            }
            if bootsel.len() > 1 {
                let drvs = bootsel
                    .iter()
                    .map(|d| d.drive.as_str())
                    .collect::<Vec<_>>()
                    .join(", ");
                return fail(
                    "ambiguous_bootsel",
                    format!(
                        "RP2040 BOOTSEL 드라이브가 {}개({}) 동시에 연결되어 있습니다. 대상 보드 한 대만 연결해 주세요.",
                        bootsel.len(),
                        drvs
                    ),
                );
            }
            bootsel[0].drive.clone()
        }
    };

    let uf2_size = fs::metadata(uf2_file).map(|m| m.len()).unwrap_or(0);
    let file_name = uf2_file
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "sofia-chaino.uf2".into());
    let dst = Path::new(&drive).join(file_name);

    let copy_res = (|| -> Result<(), String> {
        let mut src = File::open(uf2_file).map_err(|e| e.to_string())?;
        let mut out = File::create(&dst).map_err(|e| e.to_string())?;
        let mut buf = vec![0u8; 64 * 1024];
        loop {
            let n = src.read(&mut buf).map_err(|e| e.to_string())?;
            if n == 0 {
                break;
            }
            out.write_all(&buf[..n]).map_err(|e| e.to_string())?;
        }
        out.flush().map_err(|e| e.to_string())?;
        let _ = out.sync_all();
        Ok(())
    })();

    if let Err(e) = copy_res {
        return FlashResult {
            ok: false,
            stage: "copy_failed".into(),
            drive: Some(drive),
            port: None,
            uf2_size: Some(uf2_size),
            info: None,
            message: format!("펌웨어 복사 실패 ({}): {}", dst.display(), e),
        };
    }

    // Wait up to 8s for reboot into Sofia CDC
    thread::sleep(Duration::from_secs(1));
    let deadline = Instant::now() + Duration::from_secs(8);
    let mut sofia_info: Option<BoardInfo> = None;

    while Instant::now() < deadline {
        let st = detect_chaino_status(None, hana_uf2, pico_uf2);
        if st.status == "sofia" {
            if let Some(ref exp_id) = expected_board_id {
                if let Some(ref inf) = st.info {
                    if &inf.board_id == exp_id {
                        sofia_info = Some(inf.clone());
                        break;
                    }
                }
                for dev in &st.devices {
                    if dev.board_id.as_deref() == Some(exp_id.as_str()) {
                        if let Some(ref p) = dev.port {
                            let (probed, _, _) = probe_sofia_port_ex(p, Duration::from_millis(450));
                            if let Some(inf) = probed {
                                if &inf.board_id == exp_id {
                                    sofia_info = Some(inf);
                                    break;
                                }
                            }
                        }
                    }
                }
                if sofia_info.is_some() {
                    break;
                }
            } else {
                sofia_info = st.info;
                break;
            }
        }
        thread::sleep(Duration::from_millis(350));
    }

    if let Some(inf) = sofia_info {
        let port = inf.port.clone().unwrap_or_default();
        FlashResult {
            ok: true,
            stage: "ready".into(),
            drive: Some(drive.clone()),
            port: Some(port.clone()),
            uf2_size: Some(uf2_size),
            info: Some(inf),
            message: format!(
                "Sofia 펌웨어 저장 완료! ({} bytes → {}, 재부팅 후 {} 연결 확인)",
                uf2_size, drive, port
            ),
        }
    } else {
        FlashResult {
            ok: true,
            stage: "copied_waiting_usb".into(),
            drive: Some(drive.clone()),
            port: None,
            uf2_size: Some(uf2_size),
            info: None,
            message: format!(
                "Sofia 펌웨어 복사 완료 ({} bytes → {}). 보드 재부팅 중입니다 — 잠시 후 상태를 다시 확인해 주세요.",
                uf2_size, drive
            ),
        }
    }
}

//! Non-intrusive USB/COM/HID/UF2 board identification (100% native Rust port of sofia_usbid.py).
//! Never opens non-Sofia serial ports during status checks (prevents ESP32/Arduino auto-reset).

use std::collections::HashMap;
use std::fs;
use std::path::Path;
use std::time::Duration;

use serde::{Deserialize, Serialize};

use super::proto::{BoardInfo, ChainoClient};
use super::transport::Win32SerialTransport;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UsbDevice {
    pub instance_id: String,
    pub vid: Option<u16>,
    pub pid: Option<u16>,
    pub rev: Option<u16>,
    pub vid_hex: String,
    pub pid_hex: String,
    pub rev_hex: String,
    pub serial: String,
    pub manufacturer: String,
    pub product: String,
    pub description: String,
    pub interface_names: Vec<String>,
    pub ports: Vec<String>,
    pub port: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub drive: Option<String>,
    pub has_hid: bool,
    pub location: String,
    pub container_id: String,
    pub family: String,
    pub chip: Option<String>,
    pub host_id: Option<String>,
    pub mode: String,
    pub confidence: String,
    pub label: String,
    pub reason: String,
    pub probed: bool,
    pub probe_error: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub board_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub fw_version: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Uf2Drive {
    pub drive: String,
    pub info_uf2: String,
    pub family: String,
    pub chip: Option<String>,
    pub is_rp2040: bool,
    pub board_id: String,
    pub model: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PortSummary {
    pub port: String,
    pub description: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Uf2Variant {
    pub path: String,
    pub ready: bool,
    pub size: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ChainoStatus {
    pub status: String,
    pub status_detail: String,
    pub connected: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub port: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub drive: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub info_uf2: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub info: Option<BoardInfo>,
    #[serde(default)]
    pub sofia_ports: Vec<String>,
    pub location: String,
    pub message: String,
    pub uf2_path: String,
    pub uf2_ready: bool,
    pub uf2_size: u64,
    pub uf2_variants: HashMap<String, Uf2Variant>,
    pub ports: Vec<PortSummary>,
    pub bootsel_drives: Vec<Uf2Drive>,
    pub devices: Vec<UsbDevice>,
    pub foreign_boards: Vec<String>,
}

fn hex4(v: Option<u16>) -> String {
    v.map(|x| format!("{:04X}", x)).unwrap_or_default()
}

fn norm_joined(dev: &UsbDevice) -> String {
    let mut parts = Vec::new();
    for s in [&dev.product, &dev.manufacturer, &dev.description] {
        if !s.is_empty() {
            parts.push(s.to_lowercase());
        }
    }
    for s in &dev.interface_names {
        if !s.is_empty() {
            parts.push(s.to_lowercase());
        }
    }
    parts.join(" ")
}

pub fn is_sofia_identity(dev: &UsbDevice, host_id: &str) -> bool {
    let serial = dev.serial.to_uppercase();
    let joined = norm_joined(dev);
    if host_id == "chaino" || host_id == "rp2040" {
        if dev.vid == Some(0x2E8A) && dev.pid == Some(0xF05F) {
            return joined.contains("sofiascript")
                || joined.contains("sofia cdc")
                || joined.contains("sofia chaino")
                || serial.starts_with("SOFIARP2040")
                || serial.starts_with("SOFIACHAINO");
        }
        return false;
    }
    joined.contains("sofiascript") && joined.contains(&host_id.to_lowercase())
}

pub fn classify_device(mut out: UsbDevice) -> UsbDevice {
    out.vid_hex = hex4(out.vid);
    out.pid_hex = hex4(out.pid);
    out.rev_hex = hex4(out.rev);
    out.ports.sort_by(|a, b| (a.len(), a).cmp(&(b.len(), b)));
    out.ports.dedup();
    out.port = out.ports.first().cloned();

    let vid_pid = match (out.vid, out.pid) {
        (Some(v), Some(p)) => format!("{:04X}:{:04X}", v, p),
        _ => String::new(),
    };
    let prod = out.product.trim().to_string();
    let desc = out.description.trim().to_string();
    let joined = norm_joined(&out);

    let finish = |mut d: UsbDevice,
                  family: &str,
                  chip: Option<&str>,
                  host_id: Option<&str>,
                  mode: &str,
                  confidence: &str,
                  label: String,
                  reason: String| {
        d.family = family.into();
        d.chip = chip.map(Into::into);
        d.host_id = host_id.map(Into::into);
        d.mode = mode.into();
        d.confidence = confidence.into();
        d.label = label;
        d.reason = reason;
        d
    };

    // 1. Sofia firmware identity
    if is_sofia_identity(&out, "chaino") {
        let detail = if prod.is_empty() { "SofiaScript Chaino".into() } else { prod };
        return finish(
            out,
            "rp2040",
            Some("rp2040"),
            Some("chaino"),
            "sofia",
            "exact",
            "Chaino RP2040 (Sofia 펌웨어)".into(),
            format!("USB {} · {}", vid_pid, detail),
        );
    }

    if joined.contains("sofiascript") {
        for cand in ["esp32s3", "esp32s2", "esp32c3", "esp32c6", "esp32", "teensy"] {
            if joined.contains(cand) {
                let fam = if cand.starts_with("esp32") { "esp32" } else { cand };
                let detail = if !prod.is_empty() { prod } else { desc };
                return finish(
                    out,
                    fam,
                    Some(cand),
                    Some(fam),
                    "sofia",
                    "exact",
                    format!("{} (Sofia 펌웨어)", cand.to_uppercase()),
                    format!("USB {} · {}", vid_pid, detail),
                );
            }
        }
    }

    // 2. Raspberry Pi Silicon (VID 0x2E8A)
    if out.vid == Some(0x2E8A) {
        return match out.pid {
            Some(0x0003) => finish(
                out,
                "rp2040",
                Some("rp2040"),
                None,
                "bootsel",
                "exact",
                "RP2040 (BOOTSEL)".into(),
                format!("USB {} (Raspberry Pi RP2040 BOOTSEL)", vid_pid),
            ),
            Some(0x000F) => finish(
                out,
                "rp2350",
                Some("rp2350"),
                None,
                "bootsel",
                "exact",
                "RP2350 (BOOTSEL)".into(),
                format!("USB {} (Raspberry Pi RP2350 BOOTSEL — RP2040 아님)", vid_pid),
            ),
            Some(0x000A) => finish(
                out,
                "rp2040",
                Some("rp2040"),
                None,
                "serial",
                "exact",
                "RP2040 (Pico SDK CDC)".into(),
                format!("USB {} (Pico SDK USB CDC)", vid_pid),
            ),
            Some(0x0005) => finish(
                out,
                "rp2040",
                Some("rp2040"),
                None,
                "serial",
                "exact",
                "RP2040 (MicroPython)".into(),
                format!("USB {} (MicroPython RP2040)", vid_pid),
            ),
            Some(0xF05F) => {
                let d = if !prod.is_empty() {
                    prod
                } else if !desc.is_empty() {
                    desc
                } else {
                    "없음".into()
                };
                finish(
                    out,
                    "rp2040",
                    Some("rp2040"),
                    None,
                    "serial",
                    "likely",
                    "RP2040 (미확인 펌웨어)".into(),
                    format!("USB {} (문자열 미일치: {})", vid_pid, d),
                )
            }
            _ if joined.contains("rp2350") || joined.contains("pico 2") => finish(
                out,
                "rp2350",
                Some("rp2350"),
                None,
                "serial",
                "likely",
                "RP2350 (다른 펌웨어)".into(),
                format!("USB {} · {}", vid_pid, if !prod.is_empty() { prod } else { desc }),
            ),
            _ => {
                let r = if prod.is_empty() {
                    format!("USB {}", vid_pid)
                } else {
                    format!("USB {} · {}", vid_pid, prod)
                };
                finish(
                    out,
                    "rp2040",
                    Some("rp2040"),
                    None,
                    "serial",
                    "likely",
                    "RP2040 계열 (다른 펌웨어)".into(),
                    r,
                )
            }
        };
    }

    // 3. Verified RP2040 third-party compatible boards
    let rp_compat = match (out.vid, out.pid) {
        (Some(0x239A), Some(0x00F1)) => Some(("Adafruit Feather RP2040 (BOOTSEL)", "bootsel")),
        (Some(0x239A), Some(0x80F1)) => Some(("Adafruit Feather RP2040", "serial")),
        (Some(0x239A), Some(0x00F4)) => Some(("Adafruit ItsyBitsy RP2040 (BOOTSEL)", "bootsel")),
        (Some(0x239A), Some(0x80F4)) => Some(("Adafruit ItsyBitsy RP2040", "serial")),
        (Some(0x239A), Some(0x00F7)) => Some(("Adafruit QT Py RP2040 (BOOTSEL)", "bootsel")),
        (Some(0x239A), Some(0x80F7)) => Some(("Adafruit QT Py RP2040", "serial")),
        (Some(0x239A), Some(0x0105)) => Some(("Adafruit KB2040 (BOOTSEL)", "bootsel")),
        (Some(0x239A), Some(0x8105)) => Some(("Adafruit KB2040", "serial")),
        (Some(0x2886), Some(0x0042)) => Some(("Seeed XIAO RP2040 (BOOTSEL)", "bootsel")),
        (Some(0x2886), Some(0x8042)) => Some(("Seeed XIAO RP2040", "serial")),
        _ => None,
    };
    if let Some((bname, bmode)) = rp_compat {
        return finish(
            out,
            "rp2040",
            Some("rp2040"),
            None,
            bmode,
            "exact",
            bname.into(),
            format!("USB {} ({})", vid_pid, bname),
        );
    }

    // 4. Espressif native USB (VID 0x303A)
    if out.vid == Some(0x303A) {
        return match out.pid {
            Some(0x0002) => finish(
                out,
                "esp32",
                Some("esp32s2"),
                None,
                "serial",
                "exact",
                "ESP32-S2 (USB CDC)".into(),
                format!("USB {} (Espressif ESP32-S2)", vid_pid),
            ),
            Some(0x0009) => finish(
                out,
                "esp32",
                Some("esp32s3"),
                None,
                "serial",
                "exact",
                "ESP32-S3 (USB CDC)".into(),
                format!("USB {} (Espressif ESP32-S3)", vid_pid),
            ),
            Some(0x1001) => finish(
                out,
                "esp32",
                Some("esp32_usb_jtag"),
                None,
                "serial",
                "exact",
                "ESP32 계열 (USB Serial/JTAG)".into(),
                format!("USB {} (Espressif USB Serial/JTAG — S3/C3/C6 등)", vid_pid),
            ),
            Some(0x1002) => finish(
                out,
                "esp32",
                Some("esp_bridge"),
                None,
                "debug_bridge",
                "likely",
                "Espressif USB 디버그 브리지".into(),
                format!("USB {} (Espressif JTAG/UART 브리지)", vid_pid),
            ),
            _ => finish(
                out,
                "esp32",
                Some("esp32"),
                None,
                "serial",
                "likely",
                "ESP32 계열 (Espressif USB)".into(),
                format!("USB {}", vid_pid),
            ),
        };
    }

    // 5. Teensy (VID 0x16C0)
    if out.vid == Some(0x16C0) {
        let teensy = match out.pid {
            Some(0x0478) => Some(("bootloader", "HalfKay 부트로더 (HID)")),
            Some(0x0483) => Some(("serial", "USB Serial")),
            Some(0x048B) => Some(("serial", "Dual Serial")),
            Some(0x048C) => Some(("serial", "Triple Serial")),
            Some(0x0486) => Some(("hid", "RawHID")),
            Some(0x0482) => Some(("hid", "Keyboard/Mouse/Joystick")),
            Some(0x0487) => Some(("serial", "Serial + Keyboard/Mouse/Joystick")),
            Some(0x0489) => Some(("serial", "Serial + MIDI")),
            _ => None,
        };
        if let Some((tmode, tdesc)) = teensy {
            let (chip, model) = match out.rev {
                Some(0x0273) => ("teensy_lc", "Teensy LC"),
                Some(0x0274) => ("teensy31", "Teensy 3.1/3.2"),
                Some(0x0275) => ("teensy35", "Teensy 3.5"),
                Some(0x0276) => ("teensy36", "Teensy 3.6"),
                Some(0x0277) => ("teensy32", "Teensy 3.2"),
                Some(0x0279) => ("teensy40", "Teensy 4.0"),
                Some(0x0280) => ("teensy41", "Teensy 4.1"),
                Some(0x0281) => ("teensy_mm", "Teensy MicroMod"),
                _ => ("teensy", "Teensy"),
            };
            return finish(
                out,
                "teensy",
                Some(chip),
                None,
                tmode,
                "exact",
                format!("{} ({})", model, tdesc),
                format!("USB {} (PJRC {})", vid_pid, tdesc),
            );
        }
    }

    // 6. External USB-UART bridges
    let bridge = match (out.vid, out.pid) {
        (Some(0x10C4), Some(0xEA60)) => Some(("cp210x", "CP2102/CP210x")),
        (Some(0x10C4), Some(0xEA70)) => Some(("cp2105", "CP2105 Dual")),
        (Some(0x10C4), Some(0xEA71)) => Some(("cp2108", "CP2108 Quad")),
        (Some(0x1A86), Some(0x7523)) => Some(("ch340", "CH340")),
        (Some(0x1A86), Some(0x5523)) => Some(("ch341", "CH341")),
        (Some(0x1A86), Some(0x55D4)) => Some(("ch9102", "CH9102/CH343")),
        (Some(0x1A86), Some(0x55D3)) => Some(("ch343", "CH343")),
        (Some(0x0403), Some(0x6001)) => Some(("ft232r", "FT232R")),
        (Some(0x0403), Some(0x6010)) => Some(("ft2232", "FT2232")),
        (Some(0x0403), Some(0x6014)) => Some(("ft232h", "FT232H")),
        (Some(0x0403), Some(0x6015)) => Some(("ft231x", "FT231X")),
        _ => None,
    };
    if let Some((bchip, bname)) = bridge {
        return finish(
            out,
            "uart_bridge",
            Some(bchip),
            None,
            "serial",
            "ambiguous",
            format!("USB-UART 브리지 ({} · 보드 미확인)", bname),
            format!("USB {} ({} — 외장 UART 보드 후보)", vid_pid, bname),
        );
    }

    // 7. Unknown
    let mut reason = if !vid_pid.is_empty() {
        format!("USB {}", vid_pid)
    } else if !desc.is_empty() {
        desc.clone()
    } else {
        "시리얼 포트".into()
    };
    if !prod.is_empty() && !reason.contains(&prod) {
        reason = format!("{} · {}", reason, prod);
    }
    let mode = if out.ports.is_empty() { "unknown" } else { "serial" };
    let lbl = if !prod.is_empty() {
        prod
    } else if !desc.is_empty() {
        desc
    } else {
        "알 수 없는 장치".into()
    };
    finish(out, "unknown", None, None, mode, "unknown", lbl, reason)
}

pub fn parse_info_uf2(text: &str) -> (String, Option<String>, bool, String, String) {
    let mut board_id = String::new();
    let mut model = String::new();
    for line in text.lines() {
        if let Some((k, v)) = line.split_once(':') {
            match k.trim().to_lowercase().as_str() {
                "board-id" => board_id = v.trim().to_string(),
                "model" => model = v.trim().to_string(),
                _ => {}
            }
        }
    }
    let bid_u = board_id.to_uppercase();
    let mod_u = model.to_uppercase();
    if bid_u.contains("RP2350") || mod_u.contains("RP2350") || mod_u.contains("PICO 2") {
        return ("rp2350".into(), Some("rp2350".into()), false, board_id, model);
    }
    if bid_u == "RPI-RP2"
        || bid_u.starts_with("RPI-RP2-")
        || bid_u.contains("RP2040")
        || (bid_u.is_empty() && mod_u.contains("RP2040"))
    {
        return ("rp2040".into(), Some("rp2040".into()), true, board_id, model);
    }
    ("unknown".into(), None, false, board_id, model)
}

pub fn parse_vid_pid_rev(text: &str) -> (Option<u16>, Option<u16>, Option<u16>) {
    let upper = text.to_uppercase();
    let mut vid = None;
    let mut pid = None;
    let mut rev = None;

    if let Some(pos) = upper.find("VID_") {
        let rest = &upper[pos + 4..];
        if rest.len() >= 4 {
            vid = u16::from_str_radix(&rest[..4], 16).ok();
        }
    }
    if let Some(pos) = upper.find("PID_") {
        let rest = &upper[pos + 4..];
        if rest.len() >= 4 {
            pid = u16::from_str_radix(&rest[..4], 16).ok();
        }
    }
    if let Some(pos) = upper.find("REV_") {
        let rest = &upper[pos + 4..];
        if rest.len() >= 4 {
            rev = u16::from_str_radix(&rest[..4], 16).ok();
        }
    }
    (vid, pid, rev)
}

fn is_com_name(s: &str) -> bool {
    let u = s.trim().to_uppercase();
    u.starts_with("COM") && u.len() > 3 && u[3..].chars().all(|c| c.is_ascii_digit())
}

fn is_physical_usb_instance(inst_id: &str) -> bool {
    let u = inst_id.to_uppercase();
    u.starts_with("USB\\VID_") && !u.contains("&MI_")
}

fn extract_usb_serial(inst_id: &str) -> String {
    let mut parts = inst_id.split('\\');
    let _ = parts.next();
    let _ = parts.next();
    if let Some(tail) = parts.next() {
        let t = tail.trim();
        if !t.is_empty() && !t.contains('&') {
            return t.to_string();
        }
    }
    String::new()
}

fn is_bluetooth_device(inst_id: &str, texts: &[&str]) -> bool {
    let u = inst_id.to_uppercase();
    if u.starts_with("BTHENUM\\") || u.starts_with("BTH\\") {
        return true;
    }
    for t in texts {
        let tl = t.to_lowercase();
        if tl.contains("bthmodem") || tl.contains("bluetooth") {
            return true;
        }
    }
    false
}

fn make_raw_device(instance_id: String) -> UsbDevice {
    UsbDevice {
        instance_id,
        vid: None,
        pid: None,
        rev: None,
        vid_hex: String::new(),
        pid_hex: String::new(),
        rev_hex: String::new(),
        serial: String::new(),
        manufacturer: String::new(),
        product: String::new(),
        description: String::new(),
        interface_names: Vec::new(),
        ports: Vec::new(),
        port: None,
        drive: None,
        has_hid: false,
        location: String::new(),
        container_id: String::new(),
        family: "unknown".into(),
        chip: None,
        host_id: None,
        mode: "unknown".into(),
        confidence: "unknown".into(),
        label: String::new(),
        reason: String::new(),
        probed: false,
        probe_error: None,
        board_id: None,
        fw_version: None,
    }
}

#[cfg(windows)]
pub fn scan_uf2_drives() -> Vec<Uf2Drive> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::{GetDriveTypeW, GetLogicalDrives};

    let mut found = Vec::new();
    let mask = unsafe { GetLogicalDrives() };
    for idx in 0..26u32 {
        if (mask & (1 << idx)) == 0 {
            continue;
        }
        let letter = (b'A' + idx as u8) as char;
        let root = format!("{}:\\", letter);
        let wide: Vec<u16> = OsStr::new(&root)
            .encode_wide()
            .chain(std::iter::once(0))
            .collect();
        let dtype = unsafe { GetDriveTypeW(wide.as_ptr()) };
        if dtype != 2 && dtype != 3 {
            continue;
        }
        let info_path = Path::new(&root).join("INFO_UF2.TXT");
        if let Ok(text) = fs::read_to_string(&info_path) {
            let trimmed = text.chars().take(1024).collect::<String>();
            let (family, chip, is_rp2040, board_id, model) = parse_info_uf2(&trimmed);
            if family != "unknown" {
                found.push(Uf2Drive {
                    drive: root,
                    info_uf2: trimmed.trim().to_string(),
                    family,
                    chip,
                    is_rp2040,
                    board_id,
                    model,
                });
            }
        }
    }
    found
}

#[cfg(not(windows))]
pub fn scan_uf2_drives() -> Vec<Uf2Drive> {
    Vec::new()
}

pub fn find_bootsel_drives() -> Vec<Uf2Drive> {
    scan_uf2_drives()
        .into_iter()
        .filter(|d| d.is_rp2040)
        .collect()
}

#[cfg(windows)]
pub fn enumerate_usb() -> Vec<UsbDevice> {
    use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
    use windows_sys::Win32::Devices::Properties::*;
    use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
    use windows_sys::Win32::System::Registry::{RegCloseKey, RegQueryValueExW, KEY_READ};

    unsafe fn get_dev_id(devinst: u32) -> String {
        let mut buf = vec![0u16; 512];
        if CM_Get_Device_IDW(devinst, buf.as_mut_ptr(), buf.len() as u32, 0) == 0 {
            let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            return String::from_utf16_lossy(&buf[..end]);
        }
        String::new()
    }

    unsafe fn get_reg_prop_str(hdev: HDEVINFO, devdata: &mut SP_DEVINFO_DATA, prop: u32) -> String {
        let mut reg_type = 0u32;
        let mut needed = 0u32;
        SetupDiGetDeviceRegistryPropertyW(
            hdev,
            devdata,
            prop,
            &mut reg_type,
            std::ptr::null_mut(),
            0,
            &mut needed,
        );
        if needed == 0 {
            return String::new();
        }
        let mut buf = vec![0u8; needed as usize];
        if SetupDiGetDeviceRegistryPropertyW(
            hdev,
            devdata,
            prop,
            &mut reg_type,
            buf.as_mut_ptr(),
            needed,
            &mut needed,
        ) == 0
        {
            return String::new();
        }
        let u16s: Vec<u16> = buf
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        let end = u16s.iter().position(|&c| c == 0).unwrap_or(u16s.len());
        String::from_utf16_lossy(&u16s[..end]).trim().to_string()
    }

    unsafe fn get_reg_prop_multi(
        hdev: HDEVINFO,
        devdata: &mut SP_DEVINFO_DATA,
        prop: u32,
    ) -> Vec<String> {
        let mut reg_type = 0u32;
        let mut needed = 0u32;
        SetupDiGetDeviceRegistryPropertyW(
            hdev,
            devdata,
            prop,
            &mut reg_type,
            std::ptr::null_mut(),
            0,
            &mut needed,
        );
        if needed == 0 {
            return Vec::new();
        }
        let mut buf = vec![0u8; needed as usize];
        if SetupDiGetDeviceRegistryPropertyW(
            hdev,
            devdata,
            prop,
            &mut reg_type,
            buf.as_mut_ptr(),
            needed,
            &mut needed,
        ) == 0
        {
            return Vec::new();
        }
        let u16s: Vec<u16> = buf
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        String::from_utf16_lossy(&u16s)
            .split('\0')
            .filter(|s| !s.is_empty())
            .map(|s| s.to_string())
            .collect()
    }

    unsafe fn get_bus_reported_desc(hdev: HDEVINFO, devdata: &mut SP_DEVINFO_DATA) -> String {
        let mut ptype = 0u32;
        let mut needed = 0u32;
        SetupDiGetDevicePropertyW(
            hdev,
            devdata,
            &DEVPKEY_Device_BusReportedDeviceDesc,
            &mut ptype,
            std::ptr::null_mut(),
            0,
            &mut needed,
            0,
        );
        if needed == 0 || ptype != DEVPROP_TYPE_STRING {
            return String::new();
        }
        let mut buf = vec![0u8; needed as usize];
        if SetupDiGetDevicePropertyW(
            hdev,
            devdata,
            &DEVPKEY_Device_BusReportedDeviceDesc,
            &mut ptype,
            buf.as_mut_ptr(),
            needed,
            &mut needed,
            0,
        ) == 0
        {
            return String::new();
        }
        let u16s: Vec<u16> = buf
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        let end = u16s.iter().position(|&c| c == 0).unwrap_or(u16s.len());
        String::from_utf16_lossy(&u16s[..end]).trim().to_string()
    }

    unsafe fn get_com_port_name(hdev: HDEVINFO, devdata: &mut SP_DEVINFO_DATA) -> String {
        let hkey = SetupDiOpenDevRegKey(
            hdev,
            devdata,
            DICS_FLAG_GLOBAL,
            0,
            DIREG_DEV,
            KEY_READ,
        );
        if hkey.is_null() || hkey == INVALID_HANDLE_VALUE {
            return String::new();
        }
        let name: Vec<u16> = "PortName\0".encode_utf16().collect();
        let mut vtype = 0u32;
        let mut size = 128u32;
        let mut buf = vec![0u16; 64];
        let rc = RegQueryValueExW(
            hkey,
            name.as_ptr(),
            std::ptr::null_mut(),
            &mut vtype,
            buf.as_mut_ptr() as *mut u8,
            &mut size,
        );
        RegCloseKey(hkey);
        if rc == 0 {
            let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            let s = String::from_utf16_lossy(&buf[..end]).trim().to_uppercase();
            if is_com_name(&s) {
                return s;
            }
        }
        String::new()
    }

    let hdev = unsafe {
        SetupDiGetClassDevsW(
            std::ptr::null(),
            std::ptr::null(),
            std::ptr::null_mut(),
            DIGCF_PRESENT | DIGCF_ALLCLASSES,
        )
    };
    if hdev == 0 || hdev == INVALID_HANDLE_VALUE as isize {
        return Vec::new();
    }

    let mut usb_parents: HashMap<u32, UsbDevice> = HashMap::new();
    let mut child_nodes: Vec<(u32, String, String, String, bool, String, String, Vec<String>)> =
        Vec::new();

    unsafe {
        let mut idx = 0u32;
        loop {
            let mut devdata: SP_DEVINFO_DATA = std::mem::zeroed();
            devdata.cbSize = std::mem::size_of::<SP_DEVINFO_DATA>() as u32;
            if SetupDiEnumDeviceInfo(hdev, idx, &mut devdata) == 0 {
                break;
            }
            idx += 1;

            let devinst = devdata.DevInst;
            let inst_id = get_dev_id(devinst);
            if inst_id.is_empty() {
                continue;
            }

            let u_id = inst_id.to_uppercase();
            if is_physical_usb_instance(&inst_id) {
                let hwids = get_reg_prop_multi(hdev, &mut devdata, SPDRP_HARDWAREID);
                let combined = format!("{} {}", hwids.join(" "), inst_id);
                let (vid, pid, rev) = parse_vid_pid_rev(&combined);
                let bus_desc = get_bus_reported_desc(hdev, &mut devdata);
                let dev_desc = get_reg_prop_str(hdev, &mut devdata, SPDRP_DEVICEDESC);
                let friendly = get_reg_prop_str(hdev, &mut devdata, SPDRP_FRIENDLYNAME);
                let mfg = get_reg_prop_str(hdev, &mut devdata, SPDRP_MFG);
                let loc = get_reg_prop_str(hdev, &mut devdata, SPDRP_LOCATION_INFORMATION);
                let port_name = get_com_port_name(hdev, &mut devdata);

                let mut rec = make_raw_device(inst_id.clone());
                rec.vid = vid;
                rec.pid = pid;
                rec.rev = rev;
                rec.serial = extract_usb_serial(&inst_id);
                rec.manufacturer = mfg;
                rec.product = if !bus_desc.is_empty() {
                    bus_desc.clone()
                } else if !friendly.is_empty() {
                    friendly.clone()
                } else {
                    dev_desc.clone()
                };
                rec.description = if !friendly.is_empty() {
                    friendly
                } else if !dev_desc.is_empty() {
                    dev_desc
                } else {
                    bus_desc
                };
                if !port_name.is_empty() {
                    rec.ports.push(port_name.clone());
                    rec.port = Some(port_name);
                }
                rec.location = loc;
                usb_parents.insert(devinst, rec);
                continue;
            }

            let is_hid = u_id.starts_with("HID\\");
            let is_usb_mi = u_id.starts_with("USB\\VID_") && u_id.contains("&MI_");
            let is_ftdi = u_id.starts_with("FTDIBUS\\");
            let port_name = if !is_hid {
                get_com_port_name(hdev, &mut devdata)
            } else {
                String::new()
            };
            if port_name.is_empty() && !is_hid && !is_usb_mi && !is_ftdi {
                continue;
            }

            let bus_desc = get_bus_reported_desc(hdev, &mut devdata);
            let friendly = get_reg_prop_str(hdev, &mut devdata, SPDRP_FRIENDLYNAME);
            let dev_desc = get_reg_prop_str(hdev, &mut devdata, SPDRP_DEVICEDESC);
            if is_bluetooth_device(&inst_id, &[&bus_desc, &friendly, &dev_desc]) {
                continue;
            }
            let hwids = if !port_name.is_empty() {
                get_reg_prop_multi(hdev, &mut devdata, SPDRP_HARDWAREID)
            } else {
                Vec::new()
            };
            child_nodes.push((
                devinst, inst_id, port_name, bus_desc, is_hid, friendly, dev_desc, hwids,
            ));
        }
        SetupDiDestroyDeviceInfoList(hdev);
    }

    let mut standalone_ports = Vec::new();
    for (devinst, inst_id, port_name, bus_desc, is_hid, friendly, dev_desc, hwids) in child_nodes {
        let mut cur = devinst;
        let mut ancestor_key = None;
        for _ in 0..8 {
            let mut parent = 0u32;
            let rc = unsafe { CM_Get_Parent(&mut parent, cur, 0) };
            if rc != 0 || parent == 0 || parent == cur {
                break;
            }
            if usb_parents.contains_key(&parent) {
                ancestor_key = Some(parent);
                break;
            }
            cur = parent;
        }

        if let Some(akey) = ancestor_key {
            if let Some(rec) = usb_parents.get_mut(&akey) {
                if !port_name.is_empty() && !rec.ports.contains(&port_name) {
                    rec.ports.push(port_name);
                }
                if is_hid {
                    rec.has_hid = true;
                }
                for lbl in [&bus_desc, &friendly] {
                    if !lbl.is_empty() && !rec.interface_names.contains(lbl) {
                        rec.interface_names.push(lbl.clone());
                    }
                }
            }
        } else if !port_name.is_empty() {
            let combined = format!("{} {}", hwids.join(" "), inst_id);
            let (vid, pid, rev) = parse_vid_pid_rev(&combined);
            let mut rec = make_raw_device(inst_id);
            rec.vid = vid;
            rec.pid = pid;
            rec.rev = rev;
            rec.product = if !bus_desc.is_empty() {
                bus_desc.clone()
            } else if !friendly.is_empty() {
                friendly.clone()
            } else {
                dev_desc.clone()
            };
            rec.description = if !friendly.is_empty() {
                friendly
            } else if !dev_desc.is_empty() {
                dev_desc
            } else {
                bus_desc
            };
            rec.ports = vec![port_name.clone()];
            rec.port = Some(port_name);
            standalone_ports.push(rec);
        }
    }

    let mut results = Vec::new();
    for rec in usb_parents.into_values().chain(standalone_ports.into_iter()) {
        let c = classify_device(rec);
        if !c.ports.is_empty() || c.family != "unknown" {
            results.push(c);
        }
    }
    results.sort_by(|a, b| {
        let ak = (if a.port.is_some() { 0 } else { 1 }, a.port.as_deref().unwrap_or(""), a.instance_id.as_str());
        let bk = (if b.port.is_some() { 0 } else { 1 }, b.port.as_deref().unwrap_or(""), b.instance_id.as_str());
        ak.cmp(&bk)
    });
    results
}

#[cfg(not(windows))]
pub fn enumerate_usb() -> Vec<UsbDevice> {
    Vec::new()
}

pub fn probe_sofia_port_ex(port: &str, timeout: Duration) -> (Option<BoardInfo>, Option<String>, String) {
    #[cfg(windows)]
    {
        let tx = match Win32SerialTransport::open(port, 115200, 50) {
            Ok(t) => t,
            Err(e) => return (None, Some("busy".into()), e),
        };
        let mut client = ChainoClient::new(tx);
        match client.send(super::proto::PKT_HELLO, &[super::proto::HELLO_FLAG_INFO_EXT]) {
            Ok(seq) => match client.wait_for(&[super::proto::PKT_INFO], Some(seq), timeout) {
                Ok((_, _, p)) => match super::proto::parse_info_payload(&p, Some(port.to_string())) {
                    Ok(info) => (Some(info), None, String::new()),
                    Err(e) => (None, Some("no_response".into()), e),
                },
                Err(e) => (None, Some("no_response".into()), e),
            },
            Err(e) => (None, Some("no_response".into()), e),
        }
    }
    #[cfg(not(windows))]
    {
        let _ = (port, timeout);
        (None, Some("no_response".into()), "Unsupported platform".into())
    }
}

fn summarize_devices(devs: &[&UsbDevice]) -> String {
    devs.iter()
        .map(|d| {
            let lbl = if !d.label.is_empty() {
                d.label.as_str()
            } else {
                d.family.as_str()
            };
            if !d.ports.is_empty() {
                format!("{} ({})", lbl, d.ports.join(", "))
            } else if let Some(ref drv) = d.drive {
                format!("{} ({})", lbl, drv)
            } else {
                lbl.to_string()
            }
        })
        .collect::<Vec<_>>()
        .join(", ")
}

pub fn detect_chaino_status(
    preferred_port: Option<&str>,
    hana_uf2: &Path,
    pico_uf2: &Path,
) -> ChainoStatus {
    let default_uf2 = if hana_uf2.is_file() { hana_uf2 } else { pico_uf2 };
    let uf2_ready = default_uf2.is_file();
    let uf2_size = fs::metadata(default_uf2).map(|m| m.len()).unwrap_or(0);

    let mut uf2_variants = HashMap::new();
    uf2_variants.insert(
        "hana".into(),
        Uf2Variant {
            path: hana_uf2.to_string_lossy().into_owned(),
            ready: hana_uf2.is_file(),
            size: fs::metadata(hana_uf2).map(|m| m.len()).unwrap_or(0),
        },
    );
    let oled_uf2 = hana_uf2.with_file_name("sofia-chaino-oled.uf2");
    uf2_variants.insert(
        "oled".into(),
        Uf2Variant {
            path: oled_uf2.to_string_lossy().into_owned(),
            ready: oled_uf2.is_file(),
            size: fs::metadata(&oled_uf2).map(|m| m.len()).unwrap_or(0),
        },
    );
    uf2_variants.insert(
        "pico".into(),
        Uf2Variant {
            path: pico_uf2.to_string_lossy().into_owned(),
            ready: pico_uf2.is_file(),
            size: fs::metadata(pico_uf2).map(|m| m.len()).unwrap_or(0),
        },
    );

    let all_uf2 = scan_uf2_drives();
    let bootsel: Vec<Uf2Drive> = all_uf2.iter().filter(|d| d.is_rp2040).cloned().collect();
    let rp2350_bootsel: Vec<Uf2Drive> = all_uf2
        .iter()
        .filter(|d| d.family == "rp2350")
        .cloned()
        .collect();

    let mut devices = enumerate_usb();
    let has_rp2350_usb = devices.iter().any(|d| d.family == "rp2350");
    if !has_rp2350_usb {
        for drv in &rp2350_bootsel {
            let mut rec = make_raw_device(format!("UF2:{}", drv.drive));
            rec.vid = Some(0x2E8A);
            rec.pid = Some(0x000F);
            rec.vid_hex = "2E8A".into();
            rec.pid_hex = "000F".into();
            rec.manufacturer = "Raspberry Pi".into();
            rec.product = if drv.model.is_empty() { "RP2350".into() } else { drv.model.clone() };
            rec.description = if drv.board_id.is_empty() { "RP2350".into() } else { drv.board_id.clone() };
            rec.drive = Some(drv.drive.clone());
            rec.family = "rp2350".into();
            rec.chip = Some("rp2350".into());
            rec.mode = "bootsel".into();
            rec.confidence = "exact".into();
            rec.label = "RP2350 (BOOTSEL)".into();
            rec.reason = format!("INFO_UF2.TXT Board-ID: {} (RP2040 아님)", drv.board_id);
            devices.push(rec);
        }
    }

    let mut usb_ports = Vec::new();
    for d in &devices {
        for p in &d.ports {
            usb_ports.push(PortSummary {
                port: p.clone(),
                description: if !d.label.is_empty() {
                    d.label.clone()
                } else {
                    d.description.clone()
                },
            });
        }
    }

    // Decide probe targets safely (never probe ESP32/Teensy/UART bridges)
    let mut probe_targets: Vec<(String, Option<usize>)> = Vec::new();
    if let Some(pref) = preferred_port.map(str::trim).filter(|s| !s.is_empty()) {
        let pu = pref.to_uppercase();
        let dev_idx = devices
            .iter()
            .position(|d| d.ports.iter().any(|p| p.to_uppercase() == pu));
        probe_targets.push((pref.to_string(), dev_idx));
    }
    for (idx, d) in devices.iter().enumerate() {
        if is_sofia_identity(d, "chaino") {
            for p in &d.ports {
                if !probe_targets
                    .iter()
                    .any(|(tp, _)| tp.eq_ignore_ascii_case(p))
                {
                    probe_targets.push((p.clone(), Some(idx)));
                }
            }
        }
    }

    let mut sofia_boards: Vec<(BoardInfo, Option<usize>)> = Vec::new();
    let mut busy_sofia: Vec<(String, String)> = Vec::new();
    let mut wrong_host_info: Option<BoardInfo> = None;

    for (port, dev_idx) in probe_targets {
        let (info_opt, err_kind, err_msg) = probe_sofia_port_ex(&port, Duration::from_millis(450));
        if let Some(idx) = dev_idx {
            devices[idx].probed = true;
            devices[idx].probe_error = err_kind.clone();
        }
        if let Some(info) = info_opt {
            if let Some(ref hid) = info.host_id {
                if hid != "chaino" && hid != "rp2040" {
                    if let Some(idx) = dev_idx {
                        devices[idx].host_id = Some(hid.clone());
                        devices[idx].family = hid.clone();
                        devices[idx].label = format!("{} (Sofia 펌웨어)", hid.to_uppercase());
                    }
                    wrong_host_info = Some(info);
                    continue;
                }
            }
            if let Some(idx) = dev_idx {
                devices[idx].board_id = Some(info.board_id.clone());
                devices[idx].fw_version = Some(info.fw_version.clone());
            }
            sofia_boards.push((info, dev_idx));
        } else if err_kind.as_deref() == Some("busy") {
            if let Some(idx) = dev_idx {
                if is_sofia_identity(&devices[idx], "chaino") {
                    busy_sofia.push((port, err_msg));
                }
            }
        }
    }

    let foreign_boards: Vec<String> = devices
        .iter()
        .filter(|d| matches!(d.family.as_str(), "esp32" | "teensy" | "rp2350"))
        .map(|d| d.label.clone())
        .collect();

    let mut base = ChainoStatus {
        status: "disconnected".into(),
        status_detail: "disconnected".into(),
        connected: false,
        port: None,
        drive: None,
        info_uf2: None,
        info: None,
        sofia_ports: Vec::new(),
        location: String::new(),
        message: "연결된 Chaino 보드가 없습니다. USB로 연결하거나 BOOTSEL 버튼을 누른 채 연결해 주세요.".into(),
        uf2_path: default_uf2.to_string_lossy().into_owned(),
        uf2_ready,
        uf2_size,
        uf2_variants,
        ports: usb_ports,
        bootsel_drives: bootsel.clone(),
        devices: Vec::new(),
        foreign_boards,
    };

    if !sofia_boards.is_empty() {
        let (first_info, dev_idx) = sofia_boards[0].clone();
        let extra = if sofia_boards.len() > 1 {
            format!(" (외 {}대 추가 감지)", sofia_boards.len() - 1)
        } else {
            String::new()
        };
        let port = first_info.port.clone().unwrap_or_default();
        base.status = "sofia".into();
        base.status_detail = "sofia".into();
        base.connected = true;
        base.port = Some(port.clone());
        base.sofia_ports = sofia_boards
            .iter()
            .filter_map(|(i, _)| i.port.clone())
            .collect();
        base.location = dev_idx
            .map(|i| devices[i].location.clone())
            .unwrap_or_default();
        base.message = format!(
            "Chaino Sofia 펌웨어 연결됨 ({}, fw {}, 상태: {}){}",
            port, first_info.fw_version, first_info.state, extra
        );
        base.info = Some(first_info);
        base.devices = devices;
        return base;
    }

    if !bootsel.is_empty() {
        let drv = bootsel[0].drive.clone();
        let multi = if bootsel.len() > 1 {
            format!(" (BOOTSEL 드라이브 {}개 감지됨)", bootsel.len())
        } else {
            String::new()
        };
        base.status = "bootsel".into();
        base.status_detail = "bootsel".into();
        base.connected = true;
        base.drive = Some(drv.clone());
        base.info_uf2 = Some(bootsel[0].info_uf2.clone());
        base.message = format!(
            "RP2040 BOOTSEL 드라이브 감지됨 ({}) — Sofia 펌웨어(.uf2)를 저장할 수 있습니다.{}",
            drv, multi
        );
        base.devices = devices;
        return base;
    }

    if let Some((p, _)) = busy_sofia.first() {
        base.status = "serial_other".into();
        base.status_detail = "busy".into();
        base.port = Some(p.clone());
        base.message = format!(
            "Chaino Sofia 펌웨어({})가 감지되었지만 포트가 다른 프로그램에서 사용 중입니다.",
            p
        );
        base.devices = devices;
        return base;
    }

    let rp2040_usb_bootsel: Vec<&UsbDevice> = devices
        .iter()
        .filter(|d| d.family == "rp2040" && d.mode == "bootsel")
        .collect();
    if !rp2040_usb_bootsel.is_empty() {
        base.status = "serial_other".into();
        base.status_detail = "bootsel_unmounted".into();
        base.message = "RP2040 BOOTSEL USB 장치가 감지되었지만 드라이브(RPI-RP2)가 아직 마운트되지 않았습니다.".into();
        base.devices = devices;
        return base;
    }

    let rp2040_other: Vec<&UsbDevice> = devices
        .iter()
        .filter(|d| d.family == "rp2040" && d.mode != "sofia" && d.mode != "bootsel")
        .collect();
    if !rp2040_other.is_empty() {
        let summary = summarize_devices(&rp2040_other);
        base.status = "serial_other".into();
        base.status_detail = "rp2040_other_fw".into();
        base.message = format!(
            "RP2040 보드({})가 감지되었지만 Sofia 펌웨어가 설치되어 있지 않습니다. BOOTSEL 모드로 펌웨어를 저장해 주세요.",
            summary
        );
        base.devices = devices;
        return base;
    }

    if let Some(w) = wrong_host_info {
        base.status = "serial_other".into();
        base.status_detail = "foreign".into();
        base.message = format!(
            "지정한 포트({})는 Chaino가 아니라 Sofia {} 보드입니다.",
            w.port.unwrap_or_default(),
            w.host_id.unwrap_or_default()
        );
        base.devices = devices;
        return base;
    }

    let foreign_devs: Vec<&UsbDevice> = devices
        .iter()
        .filter(|d| matches!(d.family.as_str(), "esp32" | "teensy" | "rp2350"))
        .collect();
    if !foreign_devs.is_empty() {
        let summary = summarize_devices(&foreign_devs);
        base.status = "serial_other".into();
        base.status_detail = "foreign".into();
        base.message = format!(
            "RP2040 보드는 감지되지 않았고, 다른 보드가 연결되어 있습니다: {}.",
            summary
        );
        base.devices = devices;
        return base;
    }

    let bridge_devs: Vec<&UsbDevice> = devices
        .iter()
        .filter(|d| d.family == "uart_bridge")
        .collect();
    if !bridge_devs.is_empty() {
        let summary = summarize_devices(&bridge_devs);
        base.status = "serial_other".into();
        base.status_detail = "uart_bridge".into();
        base.message = format!(
            "RP2040은 감지되지 않았습니다. 외장 USB-UART 브리지({})가 연결되어 있습니다(자동 리셋 방지를 위해 포트를 열지 않았습니다).",
            summary
        );
        base.devices = devices;
        return base;
    }

    let unknown_devs: Vec<&UsbDevice> = devices
        .iter()
        .filter(|d| d.family == "unknown" && !d.ports.is_empty())
        .collect();
    if !unknown_devs.is_empty() {
        let summary = summarize_devices(&unknown_devs);
        base.status = "serial_other".into();
        base.status_detail = "unknown".into();
        base.message = format!(
            "시리얼 포트({})가 감지되었지만 RP2040 보드로 식별되지 않았습니다.",
            summary
        );
        base.devices = devices;
        return base;
    }

    base.devices = devices;
    base
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classify_sofia_and_foreign_boards() {
        let mut dev = make_raw_device("USB\\VID_2E8A&PID_F05F\\SOFIACHAINO01".into());
        dev.vid = Some(0x2E8A);
        dev.pid = Some(0xF05F);
        dev.serial = "SOFIACHAINO01".into();
        dev.product = "SofiaScript Chaino CDC".into();
        dev.ports = vec!["COM7".into()];
        let c = classify_device(dev);
        assert_eq!(c.family, "rp2040");
        assert_eq!(c.mode, "sofia");
        assert_eq!(c.confidence, "exact");
        assert!(is_sofia_identity(&c, "chaino"));

        // VID:PID alone without Sofia string must NOT match is_sofia_identity
        let mut spoof = make_raw_device("USB\\VID_2E8A&PID_F05F\\1234".into());
        spoof.vid = Some(0x2E8A);
        spoof.pid = Some(0xF05F);
        spoof.product = "Random Device".into();
        let cs = classify_device(spoof);
        assert!(!is_sofia_identity(&cs, "chaino"));
        assert_eq!(cs.confidence, "likely");

        // ESP32-S3
        let mut esp = make_raw_device("USB\\VID_303A&PID_0009\\ABC".into());
        esp.vid = Some(0x303A);
        esp.pid = Some(0x0009);
        let ce = classify_device(esp);
        assert_eq!(ce.family, "esp32");
        assert_eq!(ce.chip.as_deref(), Some("esp32s3"));
    }

    #[test]
    fn parse_uf2_distinguishes_rp2040_and_rp2350() {
        let rp2040 = parse_info_uf2("UF2 Bootloader v3.0\nModel: Raspberry Pi RP2\nBoard-ID: RPI-RP2\n");
        assert!(rp2040.2);
        assert_eq!(rp2040.0, "rp2040");

        let rp2350 = parse_info_uf2("UF2 Bootloader v1.0\nModel: Raspberry Pi Pico 2\nBoard-ID: RP2350\n");
        assert!(!rp2350.2);
        assert_eq!(rp2350.0, "rp2350");
    }
}

//! Chaino RP2040 USB CDC binary protocol client (matches firmware/rp_proto.h & chaino.py).

use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use super::cobs::{decode_frame, encode_frame};
use super::transport::Transport;

// Protocol packet types
pub const PKT_HELLO: u8 = 0x01;
pub const PKT_INFO: u8 = 0x02;
pub const PKT_GET_HOSTLIST: u8 = 0x03;
pub const PKT_HOSTLIST_CHUNK: u8 = 0x04;
pub const PKT_STOP: u8 = 0x05;
pub const PKT_UPLOAD_BEGIN: u8 = 0x06;
pub const PKT_UPLOAD_CHUNK: u8 = 0x07;
pub const PKT_UPLOAD_COMMIT: u8 = 0x08;
pub const PKT_RUN: u8 = 0x09;
pub const PKT_ERASE_SLOT: u8 = 0x0A;
pub const PKT_BOOTSEL: u8 = 0x0B;
pub const PKT_CHAIN_SCAN: u8 = 0x0C;
pub const PKT_CHAIN_SET_ADDR: u8 = 0x0D;
pub const PKT_MODULE_API: u8 = 0x0E;
pub const PKT_ACK: u8 = 0x10;
pub const PKT_NACK: u8 = 0x11;
pub const PKT_STDOUT: u8 = 0x20;
pub const PKT_STATUS: u8 = 0x21;
pub const PKT_ERROR: u8 = 0x22;
pub const PKT_CHAIN_RESULT: u8 = 0x23;

pub const HELLO_FLAG_INFO_EXT: u8 = 0x01;
pub const SLOT_FLAG_AUTORUN: u16 = 1;
pub const CHUNK_DATA_MAX: usize = 480;
pub const ERR_CLEANUP: u8 = 6;
pub const ERR_LOCAL_CLEANUP: u8 = 7;

pub fn state_name(code: u8) -> String {
    match code {
        0 => "IDLE".into(),
        1 => "RUNNING".into(),
        2 => "OOM".into(),
        3 => "ERROR".into(),
        4 => "SAFE".into(),
        5 => "SLAVE".into(),
        6 => "LOADING".into(),
        7 => "STOPPING".into(),
        other => other.to_string(),
    }
}

pub fn err_name(code: u8) -> String {
    match code {
        1 => "RUNTIME_ERROR".into(),
        2 => "STOPPED".into(),
        3 => "LOAD_OOM".into(),
        4 => "HARDFAULT".into(),
        5 => "UPLOAD_ERROR".into(),
        6 => "REMOTE_CLEANUP_FAILED".into(),
        7 => "LOCAL_CLEANUP_FAILED".into(),
        other => format!("ERR({})", other),
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Diagnostics {
    pub mem_used: u32,
    pub mem_peak: u32,
    pub largest_free: u32,
    pub pin_drops: u32,
    pub uart0_drops: u32,
    pub uart1_drops: u32,
    pub stdout_drops: u32,
    pub tx_errors: u32,
    pub stack0: u16,
    pub stack1: u16,
    pub pwm_mask: u8,
    pub pio_mask: u8,
    pub pio_words: u8,
    pub last_error: u8,
    pub owners: Vec<u8>,
    pub local_warnings: u8,
    pub remote_warnings: u8,
}

impl Diagnostics {
    fn parse(d: &[u8]) -> Option<Self> {
        if d.len() < 72 { return None; }
        let word = |i: usize| u32::from_le_bytes([d[i], d[i+1], d[i+2], d[i+3]]);
        Some(Self {
            mem_used: word(0),
            mem_peak: word(4),
            largest_free: word(8),
            pin_drops: word(12),
            uart0_drops: word(16),
            uart1_drops: word(20),
            stdout_drops: word(24),
            tx_errors: word(28),
            stack0: u16::from_le_bytes([d[32], d[33]]),
            stack1: u16::from_le_bytes([d[34], d[35]]),
            pwm_mask: d[36],
            pio_mask: d[37],
            pio_words: d[38],
            last_error: d[39],
            owners: d[40..70].to_vec(),
            local_warnings: d[70],
            remote_warnings: d[71],
        })
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BoardInfo {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub diagnostics: Option<Diagnostics>,
    pub sfc_format_ver: u16,
    pub state: String,
    pub active_slot: i8,
    pub vm_pool_bytes: u32,
    pub max_loadable_sfc_bytes: u32,
    pub slot_max_bytes: u32,
    pub host_api_hash: u32,
    pub fault_pc: u32,
    pub fault_lr: u32,
    pub board_id: String,
    pub fw_version: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub port: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub host_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub chip: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub board: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub proto_ver: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub role: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub chain_addr: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub chain_addr_hex: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub saved_addr: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub saved_addr_hex: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ChainNode {
    pub addr: u8,
    pub addr_hex: String,
    pub who: String,
}

#[derive(Debug, Clone)]
pub enum MonitorEvent {
    Stdout { text: String, is_stderr: bool },
    Error { kind: String, code: u8, message: String },
    Status { state: String, slot: i8, mem_used: u32, mem_peak: u32, message: String },
}

#[derive(Debug, Clone)]
pub struct MonitorOutcome {
    pub exit_code: i32,
    pub cleanup_warnings: Vec<String>,
    pub stop_failed: bool,
}

pub fn parse_info_payload(p: &[u8], port: Option<String>) -> Result<BoardInfo, String> {
    if p.len() < 44 {
        return Err("Malformed INFO packet".into());
    }
    let sfc_format_ver = u16::from_le_bytes([p[0], p[1]]);
    let state_code = p[2];
    let active_slot = p[3] as i8;
    let vm_pool_bytes = u32::from_le_bytes([p[4], p[5], p[6], p[7]]);
    let max_loadable_sfc_bytes = u32::from_le_bytes([p[8], p[9], p[10], p[11]]);
    let slot_max_bytes = u32::from_le_bytes([p[12], p[13], p[14], p[15]]);
    let host_api_hash = u32::from_le_bytes([p[16], p[17], p[18], p[19]]);
    let fault_pc = u32::from_le_bytes([p[20], p[21], p[22], p[23]]);
    let fault_lr = u32::from_le_bytes([p[24], p[25], p[26], p[27]]);
    let board_id = String::from_utf8_lossy(&p[28..44]).into_owned();

    let tail = &p[44..];
    let mut diagnostics = None;
    let mut host_id = None;
    let mut chip = None;
    let mut board = None;
    let mut proto_ver = None;
    let mut role = None;
    let mut chain_addr = None;
    let mut chain_addr_hex = None;
    let mut saved_addr = None;
    let mut saved_addr_hex = None;

    let fw_version = if let Some(nul) = tail.iter().position(|&b| b == 0) {
        let fw = String::from_utf8_lossy(&tail[..nul]).into_owned();
        let ext = &tail[nul + 1..];
        let mut pos = 0usize;
        let mut ok_tlv = true;
        let mut t_diag = None;
        let mut t_host_id = None;
        let mut t_chip = None;
        let mut t_board = None;
        let mut t_proto_ver = None;
        let mut t_role = None;
        let mut t_chain_addr = None;
        let mut t_saved_addr = None;

        while pos < ext.len() {
            if pos + 2 > ext.len() {
                ok_tlv = false;
                break;
            }
            let tag = ext[pos];
            let tlen = ext[pos + 1] as usize;
            pos += 2;
            if pos + tlen > ext.len() {
                ok_tlv = false;
                break;
            }
            let val = &ext[pos..pos + tlen];
            pos += tlen;
            match tag {
                0x01 => t_host_id = Some(String::from_utf8_lossy(val).into_owned()),
                0x02 => t_chip = Some(String::from_utf8_lossy(val).into_owned()),
                0x03 => t_board = Some(String::from_utf8_lossy(val).into_owned()),
                0x04 if tlen >= 1 => t_proto_ver = Some(val[0]),
                0x05 if tlen >= 1 => {
                    t_role = Some(if val[0] == 1 { "slave".into() } else { "master".into() })
                }
                0x06 if tlen >= 1 => t_chain_addr = Some(val[0]),
                0x07 if tlen >= 1 => t_saved_addr = Some(val[0]),
                0x08 => t_diag = Diagnostics::parse(val),
                _ => {}
            }
        }
        if ok_tlv {
            diagnostics = t_diag;
            host_id = t_host_id;
            chip = t_chip;
            board = t_board;
            proto_ver = t_proto_ver;
            role = t_role;
            if let Some(a) = t_chain_addr {
                chain_addr = Some(a);
                chain_addr_hex = Some(format!("0x{:02X}", a));
            }
            if let Some(a) = t_saved_addr {
                saved_addr = Some(a);
                saved_addr_hex = Some(format!("0x{:02X}", a));
            }
        }
        fw
    } else {
        String::from_utf8_lossy(tail).into_owned()
    };

    Ok(BoardInfo {
        diagnostics,
        sfc_format_ver,
        state: state_name(state_code),
        active_slot,
        vm_pool_bytes,
        max_loadable_sfc_bytes,
        slot_max_bytes,
        host_api_hash,
        fault_pc,
        fault_lr,
        board_id,
        fw_version,
        port,
        host_id,
        chip,
        board,
        proto_ver,
        role,
        chain_addr,
        chain_addr_hex,
        saved_addr,
        saved_addr_hex,
    })
}

pub fn parse_i2c_addr(spec: &str) -> Result<u8, String> {
    let s = spec.trim();
    let val = if let Some(hex) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        u32::from_str_radix(hex, 16)
            .map_err(|_| format!("잘못된 16진수 I2C 주소: {}", s))?
    } else {
        s.parse::<u32>()
            .map_err(|_| format!("잘못된 I2C 주소: {}", s))?
    };
    if val > 0xFF {
        return Err(format!("I2C 주소가 범위를 벗어났습니다: {}", s));
    }
    Ok(val as u8)
}

pub fn validate_chain_addrs(target_addr: u8, new_addr: u8) -> Result<(), String> {
    if target_addr != 0 && !(0x08..=0x77).contains(&target_addr) {
        return Err(format!(
            "대상 I2C 주소가 범위를 벗어났습니다 (0 또는 0x08..0x77, 입력: 0x{:02X})",
            target_addr
        ));
    }
    if !(0x08..=0x77).contains(&new_addr) {
        return Err(format!(
            "새 I2C 주소가 범위를 벗어났습니다 (0x08..0x77, 입력: 0x{:02X})",
            new_addr
        ));
    }
    Ok(())
}

pub struct ChainoClient<T: Transport> {
    pub tx: T,
    seq: u8,
    rxbuf: Vec<u8>,
    pub cleanup_warnings: Vec<String>,
    pub last_upload_cleanup_warnings: Vec<String>,
}

impl<T: Transport> ChainoClient<T> {
    pub fn new(tx: T) -> Self {
        Self {
            tx,
            seq: 1,
            rxbuf: Vec::with_capacity(1024),
            cleanup_warnings: Vec::new(),
            last_upload_cleanup_warnings: Vec::new(),
        }
    }

    fn next_seq(&mut self) -> u8 {
        let s = self.seq;
        self.seq = self.seq.wrapping_add(1);
        s
    }

    pub fn send(&mut self, pkt_type: u8, payload: &[u8]) -> Result<u8, String> {
        let seq = self.next_seq();
        let frame = encode_frame(pkt_type, seq, payload);
        self.tx.write_all(&frame)?;
        Ok(seq)
    }

    pub fn recv_frame(&mut self, timeout: Duration) -> Result<Option<(u8, u8, Vec<u8>)>, String> {
        let deadline = Instant::now() + timeout;
        loop {
            if let Some(idx) = self.rxbuf.iter().position(|&b| b == 0x00) {
                let raw: Vec<u8> = self.rxbuf.drain(..=idx).collect();
                let body = &raw[..raw.len() - 1];
                if body.is_empty() {
                    continue;
                }
                match decode_frame(body) {
                    Ok(frame) => return Ok(Some(frame)),
                    Err(_) => continue,
                }
            }
            if Instant::now() >= deadline {
                return Ok(None);
            }
            let chunk = self.tx.read_some(256)?;
            if !chunk.is_empty() {
                self.rxbuf.extend_from_slice(&chunk);
            } else {
                std::thread::sleep(Duration::from_millis(2));
            }
        }
    }

    fn dispatch_async(&mut self, pkt_type: u8, payload: &[u8], mut cb: Option<&mut dyn FnMut(MonitorEvent)>) {
        if pkt_type == PKT_STDOUT && !payload.is_empty() {
            let flags = payload[0];
            let text = String::from_utf8_lossy(&payload[1..]).into_owned();
            if let Some(f) = cb.as_mut() {
                f(MonitorEvent::Stdout {
                    text,
                    is_stderr: (flags & 1) != 0,
                });
            }
        } else if pkt_type == PKT_ERROR && !payload.is_empty() {
            let err_code = payload[0];
            let kind = err_name(err_code);
            let message = String::from_utf8_lossy(&payload[1..]).into_owned();
            if matches!(err_code, ERR_CLEANUP | ERR_LOCAL_CLEANUP) {
                self.cleanup_warnings.push(message.clone());
            }
            if let Some(f) = cb.as_mut() {
                f(MonitorEvent::Error {
                    kind,
                    code: err_code,
                    message,
                });
            }
        } else if pkt_type == PKT_STATUS && payload.len() >= 10 {
            let state = state_name(payload[0]);
            let slot = payload[1] as i8;
            let mem_used = u32::from_le_bytes([payload[2], payload[3], payload[4], payload[5]]);
            let mem_peak = u32::from_le_bytes([payload[6], payload[7], payload[8], payload[9]]);
            let message = String::from_utf8_lossy(&payload[10..]).into_owned();
            if let Some(f) = cb.as_mut() {
                f(MonitorEvent::Status {
                    state,
                    slot,
                    mem_used,
                    mem_peak,
                    message,
                });
            }
        }
    }

    pub fn wait_for(
        &mut self,
        expect_types: &[u8],
        seq: Option<u8>,
        timeout: Duration,
    ) -> Result<(u8, u8, Vec<u8>), String> {
        let deadline = Instant::now() + timeout;
        loop {
            let now = Instant::now();
            if now >= deadline {
                return Err(format!("Timed out waiting for packet {:?}", expect_types));
            }
            let rem = deadline.saturating_duration_since(now).max(Duration::from_millis(50));
            match self.recv_frame(rem)? {
                None => return Err(format!("Timed out waiting for packet {:?}", expect_types)),
                Some((ptype, fseq, payload)) => {
                    if expect_types.contains(&ptype) && seq.map_or(true, |s| s == fseq) {
                        return Ok((ptype, fseq, payload));
                    }
                    self.dispatch_async(ptype, &payload, None);
                }
            }
        }
    }

    pub fn hello(&mut self, ext: bool, port: Option<String>) -> Result<BoardInfo, String> {
        let payload = if ext { &[HELLO_FLAG_INFO_EXT][..] } else { &[][..] };
        let seq = self.send(PKT_HELLO, payload)?;
        let (_, _, p) = self.wait_for(&[PKT_INFO], Some(seq), Duration::from_secs(3))?;
        parse_info_payload(&p, port)
    }

    pub fn verify_chaino_target(&mut self, port: Option<String>) -> Result<BoardInfo, String> {
        let info = self.hello(true, port)?;
        if let Some(ref hid) = info.host_id {
            if hid != "chaino" && hid != "rp2040" {
                return Err(format!("연결된 보드는 Chaino가 아니라 Sofia {}입니다.", hid));
            }
        }
        Ok(info)
    }

    pub fn module_api(&mut self, addr: Option<u8>) -> Result<String, String> {
        let payload = match addr {
            Some(a) => vec![a],
            None => Vec::new(),
        };
        let seq = self.send(PKT_MODULE_API, &payload)?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_MODULE_API, PKT_NACK], Some(seq), Duration::from_secs(3))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "module API unavailable".into()
            };
            return Err(msg);
        }
        Ok(String::from_utf8_lossy(&p).into_owned())
    }

    pub fn get_hostlist(&mut self) -> Result<String, String> {
        let seq = self.send(PKT_GET_HOSTLIST, &[])?;
        let mut buf: Vec<u8> = Vec::new();
        let mut total: Option<usize> = None;

        loop {
            let (_, _, p) = self.wait_for(&[PKT_HOSTLIST_CHUNK], Some(seq), Duration::from_secs(3))?;
            if p.len() < 4 {
                return Err("Malformed HOSTLIST_CHUNK packet".into());
            }
            let off = u16::from_le_bytes([p[0], p[1]]) as usize;
            let tot = u16::from_le_bytes([p[2], p[3]]) as usize;
            let data = &p[4..];
            if total.is_none() {
                total = Some(tot);
                buf = vec![0u8; tot];
            }
            let tot_len = total.unwrap();
            if tot_len == 0 {
                return Ok(String::new());
            }
            let end = (off + data.len()).min(tot_len);
            if off < tot_len {
                buf[off..end].copy_from_slice(&data[..end - off]);
            }
            if off + data.len() >= tot_len {
                return String::from_utf8(buf).map_err(|e| format!("Invalid UTF-8 in hostlist: {}", e));
            }
        }
    }

    pub fn chain_scan(&mut self) -> Result<(Vec<ChainNode>, usize, bool), String> {
        let seq = self.send(PKT_CHAIN_SCAN, &[])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_CHAIN_RESULT, PKT_NACK], Some(seq), Duration::from_secs(6))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("CHAIN_SCAN rejected: {}", msg));
        }
        if p.is_empty() {
            return Ok((Vec::new(), 0, false));
        }
        let count = p[0] as usize;
        let mut pos = 1usize;
        let mut out = Vec::with_capacity(count);
        for _ in 0..count {
            if pos + 2 > p.len() {
                break;
            }
            let addr = p[pos];
            let wlen = p[pos + 1] as usize;
            pos += 2;
            let end = (pos + wlen).min(p.len());
            let who = String::from_utf8_lossy(&p[pos..end]).into_owned();
            pos = end;
            out.push(ChainNode {
                addr,
                addr_hex: format!("0x{:02X}", addr),
                who,
            });
        }
        let total = if pos < p.len() {
            (p[pos] as usize).max(out.len())
        } else {
            out.len()
        };
        let truncated = total > out.len();
        Ok((out, total, truncated))
    }

    pub fn chain_set_addr(&mut self, target_addr: u8, new_addr: u8) -> Result<u8, String> {
        validate_chain_addrs(target_addr, new_addr)?;
        let seq = self.send(PKT_CHAIN_SET_ADDR, &[target_addr, new_addr])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("CHAIN_SET_ADDR rejected: {}", msg));
        }
        Ok(if p.len() >= 2 { p[1] } else { new_addr })
    }

    pub fn stop(&mut self) -> Result<Vec<String>, String> {
        self.cleanup_warnings.clear();
        let seq = self.send(PKT_STOP, &[])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(4))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("STOP rejected: {}", msg));
        }
        Ok(self.cleanup_warnings.clone())
    }

    pub fn erase(&mut self, slot: i8) -> Result<(), String> {
        let seq = self.send(PKT_ERASE_SLOT, &[slot as u8])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("ERASE rejected: {}", msg));
        }
        Ok(())
    }

    pub fn bootsel(&mut self) -> Result<(), String> {
        let seq = self.send(PKT_BOOTSEL, &[])?;
        let _ = self.wait_for(&[PKT_ACK], Some(seq), Duration::from_secs(2));
        Ok(())
    }

    pub fn upload_sfc(
        &mut self,
        sfc_bytes: &[u8],
        sfc_ver: u16,
        autorun: bool,
        stop_flag: Option<&AtomicBool>,
    ) -> Result<u8, String> {
        self.cleanup_warnings.clear();
        self.last_upload_cleanup_warnings.clear();
        let crc = crc32fast::hash(sfc_bytes);
        let flags: u16 = if autorun { SLOT_FLAG_AUTORUN } else { 0 };
        let mut begin_payload = Vec::with_capacity(12);
        begin_payload.extend_from_slice(&(sfc_bytes.len() as u32).to_le_bytes());
        begin_payload.extend_from_slice(&crc.to_le_bytes());
        begin_payload.extend_from_slice(&sfc_ver.to_le_bytes());
        begin_payload.extend_from_slice(&flags.to_le_bytes());

        let seq = self.send(PKT_UPLOAD_BEGIN, &begin_payload)?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
        if !self.cleanup_warnings.is_empty() {
            self.last_upload_cleanup_warnings
                .extend(self.cleanup_warnings.drain(..));
        }
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("UPLOAD_BEGIN rejected: {}", msg));
        }

        let mut off = 0usize;
        while off < sfc_bytes.len() {
            if stop_flag.map_or(false, |f| f.load(Ordering::Relaxed)) {
                if let Ok(w) = self.stop() {
                    self.last_upload_cleanup_warnings.extend(w);
                }
                return Err("업로드가 사용자에 의해 중단되었습니다.".into());
            }
            let end = (off + CHUNK_DATA_MAX).min(sfc_bytes.len());
            let mut chunk_payload = Vec::with_capacity(4 + (end - off));
            chunk_payload.extend_from_slice(&(off as u32).to_le_bytes());
            chunk_payload.extend_from_slice(&sfc_bytes[off..end]);

            let seq = self.send(PKT_UPLOAD_CHUNK, &chunk_payload)?;
            let (ptype, _, p) =
                self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
            if !self.cleanup_warnings.is_empty() {
                self.last_upload_cleanup_warnings
                    .extend(self.cleanup_warnings.drain(..));
            }
            if ptype == PKT_NACK {
                let msg = if p.len() > 2 {
                    String::from_utf8_lossy(&p[2..]).into_owned()
                } else {
                    "failed".into()
                };
                return Err(format!("UPLOAD_CHUNK failed at {}: {}", off, msg));
            }
            off = end;
        }

        if stop_flag.map_or(false, |f| f.load(Ordering::Relaxed)) {
            if let Ok(w) = self.stop() {
                self.last_upload_cleanup_warnings.extend(w);
            }
            return Err("업로드가 사용자에 의해 중단되었습니다.".into());
        }

        let seq = self.send(PKT_UPLOAD_COMMIT, &[])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
        if !self.cleanup_warnings.is_empty() {
            self.last_upload_cleanup_warnings
                .extend(self.cleanup_warnings.drain(..));
        }
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "failed".into()
            };
            return Err(format!("UPLOAD_COMMIT failed: {}", msg));
        }
        Ok(if p.len() >= 2 { p[1] } else { 0 })
    }

    pub fn run_slot(&mut self, slot: i8) -> Result<u8, String> {
        let seq = self.send(PKT_RUN, &[slot as u8])?;
        let (ptype, _, p) =
            self.wait_for(&[PKT_ACK, PKT_NACK], Some(seq), Duration::from_secs(5))?;
        if ptype == PKT_NACK {
            let msg = if p.len() > 2 {
                String::from_utf8_lossy(&p[2..]).into_owned()
            } else {
                "rejected".into()
            };
            return Err(format!("RUN rejected: {}", msg));
        }
        Ok(if p.len() >= 2 { p[1] } else { 0 })
    }

    pub fn monitor_until_idle<F>(&mut self, stop_flag: &AtomicBool, mut on_event: F) -> MonitorOutcome
    where
        F: FnMut(MonitorEvent),
    {
        self.cleanup_warnings.clear();
        let mut done_flag = false;
        let mut rc = 0i32;
        let mut stop_sent = false;
        let mut stop_seq: Option<u8> = None;
        let mut stop_ack = false;
        let mut stop_deadline: Option<Instant> = None;
        let mut stop_failed = false;

        loop {
            if stop_flag.load(Ordering::Relaxed) && !stop_sent {
                stop_sent = true;
                stop_deadline = Some(Instant::now() + Duration::from_millis(2500));
                on_event(MonitorEvent::Stdout {
                    text: "\n[chaino] 중단 요청됨 — 보드에 STOP 전송 중...\n".into(),
                    is_stderr: true,
                });
                match self.send(PKT_STOP, &[]) {
                    Ok(seq) => stop_seq = Some(seq),
                    Err(e) => {
                        on_event(MonitorEvent::Stdout {
                            text: format!("[chaino] STOP 전송 실패: {}\n", e),
                            is_stderr: true,
                        });
                        rc = 1;
                        stop_failed = true;
                        break;
                    }
                }
            }

            if !stop_sent {
                if done_flag {
                    break;
                }
            } else {
                if done_flag && stop_ack {
                    break;
                }
                if let Some(dl) = stop_deadline {
                    if Instant::now() >= dl {
                        let mut missing = Vec::new();
                        if !stop_ack {
                            missing.push("STOP ACK");
                        }
                        if !done_flag {
                            missing.push("최종 STATUS");
                        }
                        on_event(MonitorEvent::Stdout {
                            text: format!(
                                "[chaino] ERROR: 보드 정지 확인 실패 ({} 미수신) — 보드 프로그램이 아직 실행 중일 수 있습니다.\n",
                                missing.join(", ")
                            ),
                            is_stderr: true,
                        });
                        rc = 1;
                        stop_failed = true;
                        break;
                    }
                }
            }

            let fr = match self.recv_frame(Duration::from_millis(80)) {
                Ok(Some(f)) => f,
                Ok(None) => continue,
                Err(e) => {
                    on_event(MonitorEvent::Stdout {
                        text: format!("[chaino] 통신 오류: {}\n", e),
                        is_stderr: true,
                    });
                    rc = 1;
                    break;
                }
            };

            let (ptype, fseq, payload) = fr;
            if ptype == PKT_ACK && !payload.is_empty() && payload[0] == PKT_STOP {
                if stop_seq == Some(fseq) {
                    stop_ack = true;
                }
                continue;
            }
            if ptype == PKT_NACK && !payload.is_empty() && payload[0] == PKT_STOP {
                if stop_seq == Some(fseq) {
                    let reason = if payload.len() > 2 {
                        String::from_utf8_lossy(&payload[2..]).into_owned()
                    } else {
                        "rejected".into()
                    };
                    on_event(MonitorEvent::Stdout {
                        text: format!("[chaino] ERROR: 보드가 STOP 요청을 거절했습니다 ({})\n", reason),
                        is_stderr: true,
                    });
                    rc = 1;
                    stop_failed = true;
                    break;
                }
            }

            if ptype == PKT_STATUS && payload.len() >= 10 {
                let st = state_name(payload[0]);
                let msg = String::from_utf8_lossy(&payload[10..]).into_owned();
                if matches!(st.as_str(), "IDLE" | "ERROR" | "OOM" | "SAFE")
                    && matches!(msg.as_str(), "finished" | "stopped" | "error")
                {
                    done_flag = true;
                    if msg == "error" {
                        rc = 1;
                    }
                }
            }

            self.dispatch_async(ptype, &payload, Some(&mut on_event));
        }

        if rc == 0 && !self.cleanup_warnings.is_empty() {
            rc = 3;
        }
        MonitorOutcome {
            exit_code: rc,
            cleanup_warnings: self.cleanup_warnings.clone(),
            stop_failed,
        }
    }
}

impl MonitorOutcome {
    pub fn merge_pre_warnings(mut self, mut pre_warnings: Vec<String>) -> Self {
        if !pre_warnings.is_empty() {
            pre_warnings.extend(self.cleanup_warnings);
            self.cleanup_warnings = pre_warnings;
            if self.exit_code == 0 {
                self.exit_code = 3;
            }
        }
        self
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn diagnostic_tlv_is_optional_and_bounded() {
        let mut p = vec![0; 45];
        p[2] = 7;
        assert!(parse_info_payload(&p, None).unwrap().diagnostics.is_none());
        p.extend_from_slice(&[8, 72]);
        p.resize(119, 0);
        p[47 + 40 + 15] = 3;
        p[47 + 70] = 1;
        let info = parse_info_payload(&p, None).unwrap();
        assert_eq!(info.state, "STOPPING");
        let d = info.diagnostics.unwrap();
        assert_eq!((d.owners[15], d.local_warnings), (3, 1));
        p.pop();
        assert!(parse_info_payload(&p, None).unwrap().diagnostics.is_none());
    }

    #[test]
    fn parse_info_with_tlv() {
        let mut p = Vec::new();
        p.extend_from_slice(&4u16.to_le_bytes()); // sfc_ver
        p.push(0); // IDLE
        p.push(0); // slot 0
        p.extend_from_slice(&131072u32.to_le_bytes()); // vm_pool
        p.extend_from_slice(&65536u32.to_le_bytes()); // max_loadable
        p.extend_from_slice(&65536u32.to_le_bytes()); // slot_max
        p.extend_from_slice(&0x12345678u32.to_le_bytes()); // host_hash
        p.extend_from_slice(&0u32.to_le_bytes()); // fault_pc
        p.extend_from_slice(&0u32.to_le_bytes()); // fault_lr
        p.extend_from_slice(b"E6614103E75C1234"); // 16-byte board_id
        p.extend_from_slice(b"0.3.1");
        p.push(0); // NUL separator
        // TLV 0x01: host_id = "chaino"
        p.push(0x01);
        p.push(6);
        p.extend_from_slice(b"chaino");
        // TLV 0x03: board = "hana"
        p.push(0x03);
        p.push(4);
        p.extend_from_slice(b"hana");
        // TLV 0x05: role = slave (1)
        p.push(0x05);
        p.push(1);
        p.push(1);
        // TLV 0x06: chain_addr = 0x41
        p.push(0x06);
        p.push(1);
        p.push(0x41);
        // TLV 0x07: saved_addr = 0x42
        p.push(0x07);
        p.push(1);
        p.push(0x42);

        let info = parse_info_payload(&p, Some("COM5".into())).unwrap();
        assert_eq!(info.sfc_format_ver, 4);
        assert_eq!(info.state, "IDLE");
        assert_eq!(info.fw_version, "0.3.1");
        assert_eq!(info.host_id.as_deref(), Some("chaino"));
        assert_eq!(info.board.as_deref(), Some("hana"));
        assert_eq!(info.role.as_deref(), Some("slave"));
        assert_eq!(info.chain_addr_hex.as_deref(), Some("0x41"));
        assert_eq!(info.saved_addr_hex.as_deref(), Some("0x42"));
        assert_eq!(info.port.as_deref(), Some("COM5"));
    }

    #[test]
    fn validate_i2c_address_bounds() {
        assert!(validate_chain_addrs(0, 0x40).is_ok());
        assert!(validate_chain_addrs(0x08, 0x77).is_ok());
        assert!(validate_chain_addrs(0x07, 0x40).is_err());
        assert!(validate_chain_addrs(0, 0x07).is_err());
        assert!(validate_chain_addrs(0, 0x78).is_err());
        assert_eq!(parse_i2c_addr("0x41").unwrap(), 0x41);
        assert_eq!(parse_i2c_addr("65").unwrap(), 65);
    }

    struct MockTransport {
        rx: std::collections::VecDeque<u8>,
        tx_frames: Vec<(u8, u8, Vec<u8>)>,
        on_tx: Box<dyn FnMut(u8, u8, &[u8], &mut std::collections::VecDeque<u8>) + Send>,
    }

    impl MockTransport {
        fn new<F>(on_tx: F) -> Self
        where
            F: FnMut(u8, u8, &[u8], &mut std::collections::VecDeque<u8>) + Send + 'static,
        {
            Self {
                rx: std::collections::VecDeque::new(),
                tx_frames: Vec::new(),
                on_tx: Box::new(on_tx),
            }
        }
    }

    impl Transport for MockTransport {
        fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
            let body = data.strip_suffix(&[0]).unwrap_or(data);
            let (ptype, seq, payload) = decode_frame(body)?;
            self.tx_frames.push((ptype, seq, payload.clone()));
            (self.on_tx)(ptype, seq, &payload, &mut self.rx);
            Ok(())
        }

        fn read_some(&mut self, max_bytes: usize) -> Result<Vec<u8>, String> {
            let n = max_bytes.min(self.rx.len());
            Ok(self.rx.drain(..n).collect())
        }
    }

    #[test]
    fn upload_cleanup_warnings_survive_clean_rerun() {
        let tx = MockTransport::new(|ptype, seq, _payload, rx| match ptype {
            PKT_UPLOAD_BEGIN => {
                let mut err_p = vec![ERR_LOCAL_CLEANUP];
                err_p.extend_from_slice(b"onExit failed=1");
                rx.extend(encode_frame(PKT_ERROR, 0, &err_p));
                rx.extend(encode_frame(PKT_ACK, seq, &[PKT_UPLOAD_BEGIN, 0]));
            }
            PKT_UPLOAD_CHUNK => {
                rx.extend(encode_frame(PKT_ACK, seq, &[PKT_UPLOAD_CHUNK, 0]));
            }
            PKT_UPLOAD_COMMIT => {
                rx.extend(encode_frame(PKT_ACK, seq, &[PKT_UPLOAD_COMMIT, 1]));
            }
            PKT_RUN => {
                rx.extend(encode_frame(PKT_ACK, seq, &[PKT_RUN, 1]));
                let mut st = vec![0u8, 1]; // IDLE, slot 1
                st.extend_from_slice(&128u32.to_le_bytes());
                st.extend_from_slice(&256u32.to_le_bytes());
                st.extend_from_slice(b"finished");
                rx.extend(encode_frame(PKT_STATUS, 0, &st));
            }
            _ => {}
        });

        let mut client = ChainoClient::new(tx);
        let slot = client.upload_sfc(b"dummy-sfc", 4, true, None).unwrap();
        assert_eq!(slot, 1);
        assert_eq!(client.last_upload_cleanup_warnings, vec!["onExit failed=1"]);

        let pre = std::mem::take(&mut client.last_upload_cleanup_warnings);
        client.run_slot(slot as i8).unwrap();
        let stop_flag = AtomicBool::new(false);
        let outcome = client
            .monitor_until_idle(&stop_flag, |_| {})
            .merge_pre_warnings(pre);
        assert_eq!(outcome.exit_code, 3);
        assert_eq!(outcome.cleanup_warnings, vec!["onExit failed=1"]);
    }

    #[test]
    fn module_api_local_and_remote_roundtrip() {
        let tx = MockTransport::new(|ptype, seq, payload, rx| {
            if ptype == PKT_MODULE_API {
                if payload.is_empty() {
                    rx.extend(encode_frame(PKT_MODULE_API, seq, br#"{"name":"Motor"}"#));
                } else if payload == [0x43] {
                    rx.extend(encode_frame(PKT_MODULE_API, seq, br#"{"name":"RemoteMotor"}"#));
                } else {
                    let mut nack = vec![PKT_MODULE_API, 2];
                    nack.extend_from_slice(b"module API unavailable");
                    rx.extend(encode_frame(PKT_NACK, seq, &nack));
                }
            }
        });
        let mut client = ChainoClient::new(tx);
        assert_eq!(client.module_api(None).unwrap(), r#"{"name":"Motor"}"#);
        assert_eq!(client.module_api(Some(0x43)).unwrap(), r#"{"name":"RemoteMotor"}"#);
        assert!(client.module_api(Some(0x44)).is_err());
    }
}

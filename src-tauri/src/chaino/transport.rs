//! Serial (Win32 COM with DTR/RTS) and Simulator (sim_chaino_hana.exe / sim_chaino.exe) transports.

use std::io::{Read, Write};
use std::path::Path;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError};
use std::thread;
use std::time::Duration;

#[cfg(windows)]
use std::os::windows::process::CommandExt;

#[cfg(windows)]
const CREATE_NO_WINDOW: u32 = 0x08000000;

pub trait Transport: Send {
    fn write_all(&mut self, data: &[u8]) -> Result<(), String>;
    fn read_some(&mut self, max_bytes: usize) -> Result<Vec<u8>, String>;
}

// ---------------- Win32 Serial Transport ----------------

#[cfg(windows)]
pub struct Win32SerialTransport {
    handle: windows_sys::Win32::Foundation::HANDLE,
}

#[cfg(windows)]
unsafe impl Send for Win32SerialTransport {}

#[cfg(windows)]
impl Win32SerialTransport {
    pub fn open(port: &str, baud: u32, timeout_ms: u32) -> Result<Self, String> {
        use std::ffi::OsStr;
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::Devices::Communication::*;
        use windows_sys::Win32::Foundation::{
            GetLastError, GENERIC_READ, GENERIC_WRITE, INVALID_HANDLE_VALUE,
        };
        use windows_sys::Win32::Storage::FileSystem::*;

        let dev = if port.starts_with(r"\\.\") {
            port.to_string()
        } else {
            format!(r"\\.\{}", port)
        };
        let wide: Vec<u16> = OsStr::new(&dev).encode_wide().chain(std::iter::once(0)).collect();

        let handle = unsafe {
            CreateFileW(
                wide.as_ptr(),
                GENERIC_READ | GENERIC_WRITE,
                0,
                std::ptr::null(),
                OPEN_EXISTING,
                0,
                std::ptr::null_mut(),
            )
        };
        if handle.is_null() || handle == INVALID_HANDLE_VALUE {
            let err = unsafe { GetLastError() };
            return Err(format!("시리얼 포트 {}를 열 수 없습니다 (Win32 error {})", port, err));
        }

        unsafe {
            let mut dcb: DCB = std::mem::zeroed();
            dcb.DCBlength = std::mem::size_of::<DCB>() as u32;
            GetCommState(handle, &mut dcb);
            dcb.BaudRate = baud;
            dcb.ByteSize = 8;
            dcb.Parity = NOPARITY;
            dcb.StopBits = ONESTOPBIT;
            // Enable binary mode (bit 0) + DTR_CONTROL_ENABLE (bit 4) — TinyUSB checks DTR!
            dcb._bitfield = (dcb._bitfield & !0x30) | 0x01 | 0x10;
            SetCommState(handle, &dcb);
            EscapeCommFunction(handle, SETDTR);
            EscapeCommFunction(handle, SETRTS);

            let ms = timeout_ms.max(1);
            let timeouts = COMMTIMEOUTS {
                ReadIntervalTimeout: ms,
                ReadTotalTimeoutMultiplier: 0,
                ReadTotalTimeoutConstant: ms,
                WriteTotalTimeoutMultiplier: 0,
                WriteTotalTimeoutConstant: 2000,
            };
            SetCommTimeouts(handle, &timeouts);
            PurgeComm(handle, PURGE_RXABORT | PURGE_TXABORT | PURGE_RXCLEAR | PURGE_TXCLEAR);
        }

        Ok(Self { handle })
    }
}

#[cfg(windows)]
impl Transport for Win32SerialTransport {
    fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
        use windows_sys::Win32::Foundation::GetLastError;
        use windows_sys::Win32::Storage::FileSystem::WriteFile;

        let mut offset = 0usize;
        while offset < data.len() {
            let mut written: u32 = 0;
            let ok = unsafe {
                WriteFile(
                    self.handle,
                    data[offset..].as_ptr(),
                    (data.len() - offset) as u32,
                    &mut written,
                    std::ptr::null_mut(),
                )
            };
            if ok == 0 {
                let err = unsafe { GetLastError() };
                return Err(format!("시리얼 쓰기 실패 (Win32 error {})", err));
            }
            if written == 0 {
                return Err("시리얼 쓰기 타임아웃".into());
            }
            offset += written as usize;
        }
        Ok(())
    }

    fn read_some(&mut self, max_bytes: usize) -> Result<Vec<u8>, String> {
        use windows_sys::Win32::Storage::FileSystem::ReadFile;

        let mut buf = vec![0u8; max_bytes.max(1)];
        let mut got: u32 = 0;
        let ok = unsafe {
            ReadFile(
                self.handle,
                buf.as_mut_ptr(),
                buf.len() as u32,
                &mut got,
                std::ptr::null_mut(),
            )
        };
        if ok == 0 {
            return Ok(Vec::new());
        }
        buf.truncate(got as usize);
        Ok(buf)
    }
}

#[cfg(windows)]
impl Drop for Win32SerialTransport {
    fn drop(&mut self) {
        use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
        if !self.handle.is_null() && self.handle != INVALID_HANDLE_VALUE {
            unsafe {
                CloseHandle(self.handle);
            }
        }
    }
}

// ---------------- Simulator Subprocess Transport ----------------

/// Runs sim_chaino_hana.exe / sim_chaino.exe over binary pipes with a dedicated reader thread
/// so `read_some` never blocks indefinitely and `Shift+F5` STOP responds immediately.
pub struct SimTransport {
    child: Child,
    stdin: Option<ChildStdin>,
    rx: Receiver<Vec<u8>>,
}

impl SimTransport {
    pub fn spawn(exe: &Path, flash_path: Option<&Path>, role: &str) -> Result<Self, String> {
        if !exe.is_file() {
            return Err(format!(
                "시뮬레이터 실행 파일이 없습니다: {}",
                exe.display()
            ));
        }
        let mut cmd = Command::new(exe);
        if let Some(fp) = flash_path {
            cmd.arg("--flash").arg(fp);
        }
        if !role.is_empty() {
            cmd.arg("--role").arg(role);
        }
        cmd.stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        #[cfg(windows)]
        cmd.creation_flags(CREATE_NO_WINDOW);

        let mut child = cmd
            .spawn()
            .map_err(|e| format!("시뮬레이터 실행 실패 ({}): {}", exe.display(), e))?;
        let stdin = child.stdin.take();
        let mut stdout = child
            .stdout
            .take()
            .ok_or_else(|| "시뮬레이터 stdout 파이프를 열 수 없습니다".to_string())?;

        let (tx, rx) = mpsc::channel::<Vec<u8>>();
        thread::spawn(move || {
            let mut buf = [0u8; 256];
            loop {
                match stdout.read(&mut buf) {
                    Ok(0) => break,
                    Ok(n) => {
                        if tx.send(buf[..n].to_vec()).is_err() {
                            break;
                        }
                    }
                    Err(_) => break,
                }
            }
        });

        Ok(Self { child, stdin, rx })
    }
}

impl Transport for SimTransport {
    fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
        let stdin = self
            .stdin
            .as_mut()
            .ok_or_else(|| "시뮬레이터 stdin이 닫혀 있습니다".to_string())?;
        stdin
            .write_all(data)
            .and_then(|_| stdin.flush())
            .map_err(|e| format!("시뮬레이터 쓰기 실패: {}", e))
    }

    fn read_some(&mut self, _max_bytes: usize) -> Result<Vec<u8>, String> {
        match self.rx.recv_timeout(Duration::from_millis(25)) {
            Ok(mut chunk) => {
                while let Ok(more) = self.rx.try_recv() {
                    chunk.extend_from_slice(&more);
                }
                Ok(chunk)
            }
            Err(RecvTimeoutError::Timeout) => Ok(Vec::new()),
            Err(RecvTimeoutError::Disconnected) => {
                Err("시뮬레이터 프로세스가 종료되었습니다.".into())
            }
        }
    }
}

impl Drop for SimTransport {
    fn drop(&mut self) {
        self.stdin.take();
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

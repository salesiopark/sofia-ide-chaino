"""Zero-dependency USB/HID/COM board identification for sofia-host-chaino.

Identifies RP2040, RP2350, ESP32 family, Teensy (Serial & HalfKay HID), and
external USB-UART bridges *without* opening any serial port (so boards with
DTR/RTS auto-reset circuits such as ESP32 DevKit / Arduino Uno are never reset
during background status checks).

Self-contained module (no imports from rp2040.py) so it can be shared across
independent host plugin packages under sofia-host-chaino/hosts/<id>/.
"""
import ctypes
from ctypes import wintypes
import glob
import os
import re
import subprocess
import sys


# ---------------- Board Identification Tables ----------------

# Verified RP2040 compatible board (VID, PID) pairs beyond Raspberry Pi 0x2E8A
RP2040_COMPAT_USB = {
    (0x239A, 0x00F1): ('Adafruit Feather RP2040 (BOOTSEL)', 'bootsel'),
    (0x239A, 0x80F1): ('Adafruit Feather RP2040', 'serial'),
    (0x239A, 0x00F4): ('Adafruit ItsyBitsy RP2040 (BOOTSEL)', 'bootsel'),
    (0x239A, 0x80F4): ('Adafruit ItsyBitsy RP2040', 'serial'),
    (0x239A, 0x00F7): ('Adafruit QT Py RP2040 (BOOTSEL)', 'bootsel'),
    (0x239A, 0x80F7): ('Adafruit QT Py RP2040', 'serial'),
    (0x239A, 0x0105): ('Adafruit KB2040 (BOOTSEL)', 'bootsel'),
    (0x239A, 0x8105): ('Adafruit KB2040', 'serial'),
    (0x2886, 0x0042): ('Seeed XIAO RP2040 (BOOTSEL)', 'bootsel'),
    (0x2886, 0x8042): ('Seeed XIAO RP2040', 'serial'),
}

# Teensy USB PIDs (VID 0x16C0 — PJRC / Van Ooijen Technische Informatica)
TEENSY_PIDS = {
    0x0478: ('bootloader', 'HalfKay 부트로더 (HID)'),
    0x0483: ('serial', 'USB Serial'),
    0x048B: ('serial', 'Dual Serial'),
    0x048C: ('serial', 'Triple Serial'),
    0x0486: ('hid', 'RawHID'),
    0x0482: ('hid', 'Keyboard/Mouse/Joystick'),
    0x0487: ('serial', 'Serial + Keyboard/Mouse/Joystick'),
    0x0489: ('serial', 'Serial + MIDI'),
}

# Teensy bcdDevice (REV_xxxx) model hints from PJRC cores (can be overridden by custom fw)
TEENSY_REV_HINTS = {
    0x0273: ('teensy_lc', 'Teensy LC'),
    0x0274: ('teensy31', 'Teensy 3.1/3.2'),
    0x0275: ('teensy35', 'Teensy 3.5'),
    0x0276: ('teensy36', 'Teensy 3.6'),
    0x0277: ('teensy32', 'Teensy 3.2'),
    0x0279: ('teensy40', 'Teensy 4.0'),
    0x0280: ('teensy41', 'Teensy 4.1'),
    0x0281: ('teensy_mm', 'Teensy MicroMod'),
}

# External USB-UART bridge chips (underlying MCU cannot be known without active probing)
UART_BRIDGE_USB = {
    (0x10C4, 0xEA60): ('cp210x', 'CP2102/CP210x'),
    (0x10C4, 0xEA70): ('cp2105', 'CP2105 Dual'),
    (0x10C4, 0xEA71): ('cp2108', 'CP2108 Quad'),
    (0x1A86, 0x7523): ('ch340', 'CH340'),
    (0x1A86, 0x5523): ('ch341', 'CH341'),
    (0x1A86, 0x55D4): ('ch9102', 'CH9102/CH343'),
    (0x1A86, 0x55D3): ('ch343', 'CH343'),
    (0x0403, 0x6001): ('ft232r', 'FT232R'),
    (0x0403, 0x6010): ('ft2232', 'FT2232'),
    (0x0403, 0x6014): ('ft232h', 'FT232H'),
    (0x0403, 0x6015): ('ft231x', 'FT231X'),
}


def _hex4(val):
    return f'{val:04X}' if isinstance(val, int) else ''


def _norm_strings(dev: dict) -> list:
    vals = []
    for k in ('product', 'manufacturer', 'description'):
        v = dev.get(k)
        if v:
            vals.append(str(v).lower())
    for s in dev.get('interface_names') or ():
        if s:
            vals.append(str(s).lower())
    return vals


def is_sofia_identity(dev: dict, host_id: str = 'chaino') -> bool:
    """Return True only when a USB device matches Sofia firmware identity (never VID:PID alone)."""
    if not dev:
        return False
    vid = dev.get('vid')
    pid = dev.get('pid')
    serial = str(dev.get('serial') or '').upper()
    texts = _norm_strings(dev)
    joined = ' '.join(texts)

    if host_id in ('chaino', 'rp2040'):
        if vid == 0x2E8A and pid == 0xF05F:
            if ('sofiascript' in joined or 'sofia cdc' in joined or 'sofia chaino' in joined
                    or serial.startswith('SOFIARP2040') or serial.startswith('SOFIACHAINO')):
                return True
        return False

    # Future Sofia MCU hosts: require explicit SofiaScript product/manufacturer + host_id token
    if 'sofiascript' in joined and host_id.lower() in joined:
        return True
    return False


def classify(dev: dict) -> dict:
    """Pure board classifier. Returns a shallow copy of `dev` enriched with classification fields."""
    out = dict(dev)
    vid = out.get('vid')
    pid = out.get('pid')
    rev = out.get('rev')
    out.setdefault('vid_hex', _hex4(vid))
    out.setdefault('pid_hex', _hex4(pid))
    out.setdefault('rev_hex', _hex4(rev))
    ports = list(out.get('ports') or [])
    if not ports and out.get('port'):
        ports = [out['port']]
    out['ports'] = ports
    out['port'] = ports[0] if ports else None

    vid_pid = f'{_hex4(vid)}:{_hex4(pid)}' if (vid is not None and pid is not None) else ''
    prod = (out.get('product') or '').strip()
    desc = (out.get('description') or '').strip()
    texts = _norm_strings(out)
    joined = ' '.join(texts)

    def _finish(family, chip, host_id, mode, confidence, label, reason):
        out.update({
            'family': family,
            'chip': chip,
            'host_id': host_id,
            'mode': mode,
            'confidence': confidence,
            'label': label,
            'reason': reason,
        })
        return out

    # 1. Sofia firmware identity (Chaino RP2040 & future Sofia MCU hosts)
    if is_sofia_identity(out, 'chaino'):
        detail = prod or 'SofiaScript Chaino'
        return _finish(
            'rp2040', 'rp2040', 'chaino', 'sofia', 'exact',
            'Chaino RP2040 (Sofia 펌웨어)',
            f'USB {vid_pid} · {detail}',
        )

    if 'sofiascript' in joined:
        for candidate in ('esp32s3', 'esp32s2', 'esp32c3', 'esp32c6', 'esp32', 'teensy'):
            if candidate in joined:
                fam = 'esp32' if candidate.startswith('esp32') else candidate
                return _finish(
                    fam, candidate, fam, 'sofia', 'exact',
                    f'{candidate.upper()} (Sofia 펌웨어)',
                    f'USB {vid_pid} · {prod or desc}',
                )

    # 2. Raspberry Pi Silicon (VID 0x2E8A)
    if vid == 0x2E8A:
        if pid == 0x0003:
            return _finish(
                'rp2040', 'rp2040', None, 'bootsel', 'exact',
                'RP2040 (BOOTSEL)',
                f'USB {vid_pid} (Raspberry Pi RP2040 BOOTSEL)',
            )
        if pid == 0x000F:
            return _finish(
                'rp2350', 'rp2350', None, 'bootsel', 'exact',
                'RP2350 (BOOTSEL)',
                f'USB {vid_pid} (Raspberry Pi RP2350 BOOTSEL — RP2040 아님)',
            )
        if pid == 0x000A:
            return _finish(
                'rp2040', 'rp2040', None, 'serial', 'exact',
                'RP2040 (Pico SDK CDC)',
                f'USB {vid_pid} (Pico SDK USB CDC)',
            )
        if pid == 0x0005:
            return _finish(
                'rp2040', 'rp2040', None, 'serial', 'exact',
                'RP2040 (MicroPython)',
                f'USB {vid_pid} (MicroPython RP2040)',
            )
        if pid == 0xF05F:
            # VID:PID matches Sofia PID, but product/string did not confirm SofiaScript
            return _finish(
                'rp2040', 'rp2040', None, 'serial', 'likely',
                'RP2040 (미확인 펌웨어)',
                f'USB {vid_pid} (문자열 미일치: {prod or desc or "없음"})',
            )
        if 'rp2350' in joined or 'pico 2' in joined:
            return _finish(
                'rp2350', 'rp2350', None, 'serial', 'likely',
                'RP2350 (다른 펌웨어)',
                f'USB {vid_pid} · {prod or desc}',
            )
        return _finish(
            'rp2040', 'rp2040', None, 'serial', 'likely',
            'RP2040 계열 (다른 펌웨어)',
            f'USB {vid_pid}' + (f' · {prod}' if prod else ''),
        )

    # 3. Verified RP2040 third-party compatible boards
    if (vid, pid) in RP2040_COMPAT_USB:
        bname, bmode = RP2040_COMPAT_USB[(vid, pid)]
        return _finish(
            'rp2040', 'rp2040', None, bmode, 'exact',
            bname,
            f'USB {vid_pid} ({bname})',
        )

    # 4. Espressif native USB (VID 0x303A)
    if vid == 0x303A:
        if pid == 0x0002:
            return _finish(
                'esp32', 'esp32s2', None, 'serial', 'exact',
                'ESP32-S2 (USB CDC)',
                f'USB {vid_pid} (Espressif ESP32-S2)',
            )
        if pid == 0x0009:
            return _finish(
                'esp32', 'esp32s3', None, 'serial', 'exact',
                'ESP32-S3 (USB CDC)',
                f'USB {vid_pid} (Espressif ESP32-S3)',
            )
        if pid == 0x1001:
            return _finish(
                'esp32', 'esp32_usb_jtag', None, 'serial', 'exact',
                'ESP32 계열 (USB Serial/JTAG)',
                f'USB {vid_pid} (Espressif USB Serial/JTAG — S3/C3/C6 등)',
            )
        if pid == 0x1002:
            return _finish(
                'esp32', 'esp_bridge', None, 'debug_bridge', 'likely',
                'Espressif USB 디버그 브리지',
                f'USB {vid_pid} (Espressif JTAG/UART 브리지 — 타깃 칩 미확인)',
            )
        return _finish(
            'esp32', 'esp32', None, 'serial', 'likely',
            'ESP32 계열 (Espressif USB)',
            f'USB {vid_pid}' + (f' · {prod}' if prod else ''),
        )

    # 5. Teensy (VID 0x16C0)
    if vid == 0x16C0 and pid in TEENSY_PIDS:
        tmode, tdesc = TEENSY_PIDS[pid]
        chip, model_name = TEENSY_REV_HINTS.get(rev, ('teensy', 'Teensy'))
        rev_note = f', bcdDevice 0x{rev:04X}' if isinstance(rev, int) else ''
        return _finish(
            'teensy', chip, None, tmode, 'exact',
            f'{model_name} ({tdesc})',
            f'USB {vid_pid} (PJRC {tdesc}{rev_note})',
        )

    # 6. External USB-UART bridges (ambiguous — could be ESP32 DevKit, Arduino Uno/Nano, etc.)
    if (vid, pid) in UART_BRIDGE_USB:
        bchip, bname = UART_BRIDGE_USB[(vid, pid)]
        return _finish(
            'uart_bridge', bchip, None, 'serial', 'ambiguous',
            f'USB-UART 브리지 ({bname} · 보드 미확인)',
            f'USB {vid_pid} ({bname} — ESP32/Arduino 등 외장 UART 보드 후보)',
        )

    # 7. Fallback for unknown serial / USB devices
    reason = f'USB {vid_pid}' if vid_pid else (desc or '시리얼 포트')
    if prod and prod not in reason:
        reason = f'{reason} · {prod}'
    return _finish(
        'unknown', None, None, 'serial' if ports else 'unknown', 'unknown',
        prod or desc or '알 수 없는 장치',
        reason,
    )


def parse_info_uf2(text: str) -> dict:
    """Parse INFO_UF2.TXT Board-ID / Model fields accurately (separates RP2040 from RP2350)."""
    board_id = ''
    model = ''
    for line in (text or '').splitlines():
        if ':' not in line:
            continue
        k, v = line.split(':', 1)
        kl = k.strip().lower()
        val = v.strip()
        if kl == 'board-id':
            board_id = val
        elif kl == 'model':
            model = val

    bid_u = board_id.upper()
    mod_u = model.upper()

    if 'RP2350' in bid_u or 'RP2350' in mod_u or 'PICO 2' in mod_u:
        return {
            'family': 'rp2350',
            'chip': 'rp2350',
            'is_rp2040': False,
            'board_id': board_id,
            'model': model,
        }
    if bid_u == 'RPI-RP2' or bid_u.startswith('RPI-RP2-') or 'RP2040' in bid_u or (not bid_u and 'RP2040' in mod_u):
        return {
            'family': 'rp2040',
            'chip': 'rp2040',
            'is_rp2040': True,
            'board_id': board_id,
            'model': model,
        }
    return {
        'family': 'unknown',
        'chip': None,
        'is_rp2040': False,
        'board_id': board_id,
        'model': model,
    }


# ---------------- Hardware ID Parsing Helpers ----------------

_RE_VID_PID = re.compile(r'VID_([0-9A-Fa-f]{4})[&+]PID_([0-9A-Fa-f]{4})')
_RE_REV = re.compile(r'REV_([0-9A-Fa-f]{4})')
_RE_COM = re.compile(r'^COM\d+$', re.IGNORECASE)


def parse_vid_pid_rev(text: str):
    """Extract (vid, pid, rev) ints from a Windows Device Instance ID or Hardware ID string."""
    vid = pid = rev = None
    m = _RE_VID_PID.search(text or '')
    if m:
        vid = int(m.group(1), 16)
        pid = int(m.group(2), 16)
    mr = _RE_REV.search(text or '')
    if mr:
        rev = int(mr.group(1), 16)
    return vid, pid, rev


def _is_physical_usb_instance(inst_id: str) -> bool:
    u = (inst_id or '').upper()
    return u.startswith('USB\\VID_') and '&MI_' not in u


def _extract_usb_serial(inst_id: str) -> str:
    parts = (inst_id or '').split('\\')
    if len(parts) >= 3:
        tail = parts[2].strip()
        # Windows fabricates instance IDs containing '&' when USB device lacks a serial string
        if tail and '&' not in tail:
            return tail
    return ''


def _is_bluetooth_device(inst_id: str, *texts) -> bool:
    u = (inst_id or '').upper()
    if u.startswith('BTHENUM\\') or u.startswith('BTH\\'):
        return True
    for t in texts:
        tl = (t or '').lower()
        if 'bthmodem' in tl or 'bluetooth' in tl:
            return True
    return False


# ---------------- Windows Zero-Dependency SetupAPI + cfgmgr32 Enumerator ----------------

def _enumerate_windows():
    """Enumerate present USB/COM/HID devices via Win32 SetupAPI + cfgmgr32 (zero dependencies)."""
    setupapi = ctypes.WinDLL('setupapi', use_last_error=True)
    cfgmgr32 = ctypes.WinDLL('cfgmgr32', use_last_error=True)
    advapi32 = ctypes.WinDLL('advapi32', use_last_error=True)

    HDEVINFO = ctypes.c_void_p
    HKEY = ctypes.c_void_p
    DEVINST = ctypes.c_uint32
    INVALID_HANDLE = ctypes.c_void_p(-1).value

    DIGCF_PRESENT = 0x00000002
    DIGCF_ALLCLASSES = 0x00000004
    DICS_FLAG_GLOBAL = 0x00000001
    DIREG_DEV = 0x00000001
    KEY_READ = 0x00020019

    SPDRP_DEVICEDESC = 0x00000000
    SPDRP_HARDWAREID = 0x00000001
    SPDRP_MFG = 0x0000000B
    SPDRP_FRIENDLYNAME = 0x0000000C
    SPDRP_LOCATION_INFORMATION = 0x0000000D

    DEVPROP_TYPE_STRING = 0x00000012
    DEVPROP_TYPE_GUID = 0x0000000D

    class GUID(ctypes.Structure):
        _fields_ = [
            ('Data1', ctypes.c_uint32),
            ('Data2', ctypes.c_uint16),
            ('Data3', ctypes.c_uint16),
            ('Data4', ctypes.c_ubyte * 8),
        ]

    class DEVPROPKEY(ctypes.Structure):
        _fields_ = [
            ('fmtid', GUID),
            ('pid', ctypes.c_uint32),
        ]

    class SP_DEVINFO_DATA(ctypes.Structure):
        _fields_ = [
            ('cbSize', ctypes.c_uint32),
            ('ClassGuid', GUID),
            ('DevInst', DEVINST),
            ('Reserved', ctypes.c_void_p),
        ]

    DEVPKEY_BUS_REPORTED_DESC = DEVPROPKEY(
        GUID(0x540B947E, 0x8B40, 0x45BC, (ctypes.c_ubyte * 8)(0xA8, 0xA2, 0x6A, 0x0B, 0x89, 0x4C, 0xBD, 0xA2)),
        4,
    )
    DEVPKEY_CONTAINER_ID = DEVPROPKEY(
        GUID(0x8C7ED206, 0x3F8A, 0x4827, (ctypes.c_ubyte * 8)(0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C)),
        2,
    )

    setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD]
    setupapi.SetupDiGetClassDevsW.restype = HDEVINFO
    setupapi.SetupDiDestroyDeviceInfoList.argtypes = [HDEVINFO]
    setupapi.SetupDiDestroyDeviceInfoList.restype = wintypes.BOOL
    setupapi.SetupDiEnumDeviceInfo.argtypes = [HDEVINFO, wintypes.DWORD, ctypes.POINTER(SP_DEVINFO_DATA)]
    setupapi.SetupDiEnumDeviceInfo.restype = wintypes.BOOL
    setupapi.SetupDiGetDeviceRegistryPropertyW.argtypes = [
        HDEVINFO, ctypes.POINTER(SP_DEVINFO_DATA), wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    setupapi.SetupDiGetDeviceRegistryPropertyW.restype = wintypes.BOOL
    setupapi.SetupDiGetDevicePropertyW.argtypes = [
        HDEVINFO, ctypes.POINTER(SP_DEVINFO_DATA), ctypes.POINTER(DEVPROPKEY),
        ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p, wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD), wintypes.DWORD,
    ]
    setupapi.SetupDiGetDevicePropertyW.restype = wintypes.BOOL
    setupapi.SetupDiOpenDevRegKey.argtypes = [
        HDEVINFO, ctypes.POINTER(SP_DEVINFO_DATA), wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    ]
    setupapi.SetupDiOpenDevRegKey.restype = HKEY

    cfgmgr32.CM_Get_Device_IDW.argtypes = [DEVINST, wintypes.LPWSTR, ctypes.c_ulong, ctypes.c_ulong]
    cfgmgr32.CM_Get_Device_IDW.restype = ctypes.c_uint32
    cfgmgr32.CM_Get_Parent.argtypes = [ctypes.POINTER(DEVINST), DEVINST, ctypes.c_ulong]
    cfgmgr32.CM_Get_Parent.restype = ctypes.c_uint32

    advapi32.RegQueryValueExW.argtypes = [
        HKEY, wintypes.LPCWSTR, ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD),
        ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD),
    ]
    advapi32.RegQueryValueExW.restype = ctypes.c_long
    advapi32.RegCloseKey.argtypes = [HKEY]
    advapi32.RegCloseKey.restype = ctypes.c_long

    def get_dev_id(devinst: int) -> str:
        buf = ctypes.create_unicode_buffer(512)
        if cfgmgr32.CM_Get_Device_IDW(devinst, buf, 512, 0) == 0:
            return buf.value
        return ''

    def get_reg_prop_str(hdev, devdata, prop: int) -> str:
        reg_type = wintypes.DWORD(0)
        needed = wintypes.DWORD(0)
        setupapi.SetupDiGetDeviceRegistryPropertyW(hdev, ctypes.byref(devdata), prop, ctypes.byref(reg_type), None, 0, ctypes.byref(needed))
        if needed.value == 0:
            return ''
        buf = ctypes.create_string_buffer(needed.value)
        if not setupapi.SetupDiGetDeviceRegistryPropertyW(hdev, ctypes.byref(devdata), prop, ctypes.byref(reg_type), buf, needed.value, ctypes.byref(needed)):
            return ''
        raw = buf.raw[:needed.value]
        try:
            text = raw.decode('utf-16-le', errors='replace')
        except Exception:
            return ''
        return text.split('\x00', 1)[0].strip()

    def get_reg_prop_multi(hdev, devdata, prop: int) -> list:
        reg_type = wintypes.DWORD(0)
        needed = wintypes.DWORD(0)
        setupapi.SetupDiGetDeviceRegistryPropertyW(hdev, ctypes.byref(devdata), prop, ctypes.byref(reg_type), None, 0, ctypes.byref(needed))
        if needed.value == 0:
            return []
        buf = ctypes.create_string_buffer(needed.value)
        if not setupapi.SetupDiGetDeviceRegistryPropertyW(hdev, ctypes.byref(devdata), prop, ctypes.byref(reg_type), buf, needed.value, ctypes.byref(needed)):
            return []
        text = buf.raw[:needed.value].decode('utf-16-le', errors='replace')
        return [s for s in text.split('\x00') if s]

    def get_dev_prop_str(hdev, devdata, key: DEVPROPKEY) -> str:
        ptype = wintypes.DWORD(0)
        needed = wintypes.DWORD(0)
        setupapi.SetupDiGetDevicePropertyW(hdev, ctypes.byref(devdata), ctypes.byref(key), ctypes.byref(ptype), None, 0, ctypes.byref(needed), 0)
        if needed.value == 0 or ptype.value != DEVPROP_TYPE_STRING:
            return ''
        buf = ctypes.create_string_buffer(needed.value)
        if not setupapi.SetupDiGetDevicePropertyW(hdev, ctypes.byref(devdata), ctypes.byref(key), ctypes.byref(ptype), buf, needed.value, ctypes.byref(needed), 0):
            return ''
        return buf.raw[:needed.value].decode('utf-16-le', errors='replace').split('\x00', 1)[0].strip()

    def get_container_guid(hdev, devdata) -> str:
        ptype = wintypes.DWORD(0)
        g = GUID()
        needed = wintypes.DWORD(0)
        ok = setupapi.SetupDiGetDevicePropertyW(
            hdev, ctypes.byref(devdata), ctypes.byref(DEVPKEY_CONTAINER_ID),
            ctypes.byref(ptype), ctypes.byref(g), ctypes.sizeof(g), ctypes.byref(needed), 0,
        )
        if not ok or ptype.value != DEVPROP_TYPE_GUID:
            return ''
        d4 = bytes(g.Data4)
        return (
            f'{{{g.Data1:08x}-{g.Data2:04x}-{g.Data3:04x}-'
            f'{d4[0]:02x}{d4[1]:02x}-{d4[2]:02x}{d4[3]:02x}{d4[4]:02x}{d4[5]:02x}{d4[6]:02x}{d4[7]:02x}}}'
        )

    def get_com_port_name(hdev, devdata) -> str:
        hkey = setupapi.SetupDiOpenDevRegKey(hdev, ctypes.byref(devdata), DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ)
        if not hkey or hkey == INVALID_HANDLE:
            return ''
        try:
            vtype = wintypes.DWORD(0)
            size = wintypes.DWORD(128)
            buf = ctypes.create_unicode_buffer(64)
            rc = advapi32.RegQueryValueExW(hkey, 'PortName', None, ctypes.byref(vtype), buf, ctypes.byref(size))
            if rc == 0 and _RE_COM.match(buf.value.strip()):
                return buf.value.strip().upper()
            return ''
        finally:
            advapi32.RegCloseKey(hkey)

    hdev = setupapi.SetupDiGetClassDevsW(None, None, None, DIGCF_PRESENT | DIGCF_ALLCLASSES)
    if not hdev or hdev == INVALID_HANDLE:
        raise OSError(f'SetupDiGetClassDevsW failed (error {ctypes.get_last_error()})')

    usb_parents = {}   # devinst -> raw device dict
    child_nodes = []   # (devinst, inst_id, port_name, iface_desc, is_hid, friendly, desc, hwid_list)

    try:
        idx = 0
        while True:
            devdata = SP_DEVINFO_DATA()
            devdata.cbSize = ctypes.sizeof(SP_DEVINFO_DATA)
            if not setupapi.SetupDiEnumDeviceInfo(hdev, idx, ctypes.byref(devdata)):
                break
            idx += 1

            devinst = int(devdata.DevInst)
            inst_id = get_dev_id(devinst)
            if not inst_id:
                continue

            u_id = inst_id.upper()
            if _is_physical_usb_instance(inst_id):
                hwids = get_reg_prop_multi(hdev, devdata, SPDRP_HARDWAREID)
                vid, pid, rev = parse_vid_pid_rev(' '.join(hwids) + ' ' + inst_id)
                bus_desc = get_dev_prop_str(hdev, devdata, DEVPKEY_BUS_REPORTED_DESC)
                dev_desc = get_reg_prop_str(hdev, devdata, SPDRP_DEVICEDESC)
                friendly = get_reg_prop_str(hdev, devdata, SPDRP_FRIENDLYNAME)
                mfg = get_reg_prop_str(hdev, devdata, SPDRP_MFG)
                loc = get_reg_prop_str(hdev, devdata, SPDRP_LOCATION_INFORMATION)
                cid = get_container_guid(hdev, devdata)
                port_name = get_com_port_name(hdev, devdata)

                rec = {
                    'instance_id': inst_id,
                    'vid': vid,
                    'pid': pid,
                    'rev': rev,
                    'serial': _extract_usb_serial(inst_id),
                    'manufacturer': mfg,
                    'product': bus_desc or friendly or dev_desc,
                    'description': friendly or dev_desc or bus_desc,
                    'interface_names': [],
                    'ports': [port_name] if port_name else [],
                    'port': port_name or None,
                    'has_hid': False,
                    'location': loc,
                    'container_id': cid,
                }
                usb_parents[devinst] = rec
                continue

            # Candidate child/non-USB nodes: COM ports, USB composite interfaces, HID, FTDIBUS
            is_hid = u_id.startswith('HID\\')
            is_usb_mi = u_id.startswith('USB\\VID_') and '&MI_' in u_id
            is_ftdi = u_id.startswith('FTDIBUS\\')
            port_name = ''
            if not is_hid:
                port_name = get_com_port_name(hdev, devdata)
            if not (port_name or is_hid or is_usb_mi or is_ftdi):
                continue

            bus_desc = get_dev_prop_str(hdev, devdata, DEVPKEY_BUS_REPORTED_DESC)
            friendly = get_reg_prop_str(hdev, devdata, SPDRP_FRIENDLYNAME)
            dev_desc = get_reg_prop_str(hdev, devdata, SPDRP_DEVICEDESC)
            if _is_bluetooth_device(inst_id, bus_desc, friendly, dev_desc):
                continue
            hwids = get_reg_prop_multi(hdev, devdata, SPDRP_HARDWAREID) if port_name else []
            child_nodes.append((devinst, inst_id, port_name, bus_desc, is_hid, friendly, dev_desc, hwids))
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(hdev)

    def find_usb_ancestor(devinst: int):
        cur = devinst
        for _ in range(8):
            parent = DEVINST(0)
            if cfgmgr32.CM_Get_Parent(ctypes.byref(parent), cur, 0) != 0:
                return None
            p = int(parent.value)
            if p == 0 or p == cur:
                return None
            if p in usb_parents:
                return usb_parents[p]
            cur = p
        return None

    standalone_ports = []
    for devinst, inst_id, port_name, bus_desc, is_hid, friendly, dev_desc, hwids in child_nodes:
        parent_rec = find_usb_ancestor(devinst)
        if parent_rec is not None:
            if port_name and port_name not in parent_rec['ports']:
                parent_rec['ports'].append(port_name)
            if is_hid:
                parent_rec['has_hid'] = True
            for label in (bus_desc, friendly):
                if label and label not in parent_rec['interface_names']:
                    parent_rec['interface_names'].append(label)
        elif port_name:
            vid, pid, rev = parse_vid_pid_rev(' '.join(hwids) + ' ' + inst_id)
            standalone_ports.append({
                'instance_id': inst_id,
                'vid': vid,
                'pid': pid,
                'rev': rev,
                'serial': '',
                'manufacturer': '',
                'product': bus_desc or friendly or dev_desc,
                'description': friendly or dev_desc or bus_desc,
                'interface_names': [],
                'ports': [port_name],
                'port': port_name,
                'has_hid': False,
                'location': '',
                'container_id': '',
            })

    # Keep only devices that have a COM port OR classify as a known MCU/bootloader/bridge
    results = []
    for rec in list(usb_parents.values()) + standalone_ports:
        rec['ports'] = sorted(rec['ports'], key=lambda s: (len(s), s))
        rec['port'] = rec['ports'][0] if rec['ports'] else None
        c = classify(rec)
        if c['ports'] or c['family'] != 'unknown':
            results.append(c)

    results.sort(key=lambda d: (0 if d.get('port') else 1, d.get('port') or '', d.get('instance_id') or ''))
    return results


def _enumerate_windows_serialcomm_fallback():
    """Minimal registry fallback if SetupAPI fails (port names only; never triggers auto-HELLO)."""
    import winreg
    out = []
    try:
        key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DEVICEMAP\SERIALCOMM')
        idx = 0
        while True:
            try:
                name, val, _ = winreg.EnumValue(key, idx)
                idx += 1
            except OSError:
                break
            desc = str(name)
            port = str(val).upper()
            if _is_bluetooth_device('', desc):
                continue
            out.append(classify({
                'instance_id': desc,
                'vid': None,
                'pid': None,
                'rev': None,
                'serial': '',
                'manufacturer': '',
                'product': '',
                'description': desc,
                'interface_names': [],
                'ports': [port],
                'port': port,
                'has_hid': False,
                'location': '',
                'container_id': '',
            }))
        winreg.CloseKey(key)
    except OSError:
        pass
    out.sort(key=lambda d: (len(d.get('port') or ''), d.get('port') or ''))
    return out


# ---------------- Linux / macOS Enumerators ----------------

def _read_sysfs(path: str) -> str:
    try:
        with open(path, 'r', encoding='utf-8', errors='replace') as f:
            return f.read().strip()
    except OSError:
        return ''


def _enumerate_linux():
    """Enumerate USB devices & tty ports via /sys/bus/usb/devices + /sys/class/tty."""
    usb_by_real = {}
    for dev_dir in sorted(glob.glob('/sys/bus/usb/devices/*')):
        vid_s = _read_sysfs(os.path.join(dev_dir, 'idVendor'))
        pid_s = _read_sysfs(os.path.join(dev_dir, 'idProduct'))
        if not vid_s or not pid_s:
            continue
        try:
            vid = int(vid_s, 16)
            pid = int(pid_s, 16)
        except ValueError:
            continue
        bcd_s = _read_sysfs(os.path.join(dev_dir, 'bcdDevice'))
        rev = int(bcd_s, 16) if bcd_s else None
        real = os.path.realpath(dev_dir)
        usb_by_real[real] = {
            'instance_id': os.path.basename(dev_dir),
            'vid': vid,
            'pid': pid,
            'rev': rev,
            'serial': _read_sysfs(os.path.join(dev_dir, 'serial')),
            'manufacturer': _read_sysfs(os.path.join(dev_dir, 'manufacturer')),
            'product': _read_sysfs(os.path.join(dev_dir, 'product')),
            'description': _read_sysfs(os.path.join(dev_dir, 'product')),
            'interface_names': [],
            'ports': [],
            'port': None,
            'has_hid': False,
            'location': os.path.basename(dev_dir),
            'container_id': '',
        }

    for tty_dir in sorted(glob.glob('/sys/class/tty/ttyACM*') + glob.glob('/sys/class/tty/ttyUSB*')):
        dev_link = os.path.join(tty_dir, 'device')
        if not os.path.exists(dev_link):
            continue
        real = os.path.realpath(dev_link)
        port_path = '/dev/' + os.path.basename(tty_dir)
        cur = real
        matched = None
        for _ in range(6):
            if cur in usb_by_real:
                matched = usb_by_real[cur]
                break
            nxt = os.path.dirname(cur)
            if nxt == cur:
                break
            cur = nxt
        if matched is not None:
            matched['ports'].append(port_path)
            iface = _read_sysfs(os.path.join(real, 'interface'))
            if iface and iface not in matched['interface_names']:
                matched['interface_names'].append(iface)

    results = []
    for rec in usb_by_real.values():
        rec['ports'].sort()
        rec['port'] = rec['ports'][0] if rec['ports'] else None
        c = classify(rec)
        if c['ports'] or c['family'] != 'unknown':
            results.append(c)
    return results


def _enumerate_macos():
    """Best-effort macOS USB enumeration via pyserial or ioreg."""
    results = []
    try:
        import serial.tools.list_ports as lp
        for p in lp.comports():
            if _is_bluetooth_device(p.hwid or '', p.description or '', p.device or ''):
                continue
            results.append(classify({
                'instance_id': p.hwid or p.device,
                'vid': p.vid,
                'pid': p.pid,
                'rev': None,
                'serial': p.serial_number or '',
                'manufacturer': p.manufacturer or '',
                'product': p.product or p.description or '',
                'description': p.description or '',
                'interface_names': [p.interface] if getattr(p, 'interface', None) else [],
                'ports': [p.device],
                'port': p.device,
                'has_hid': False,
                'location': p.location or '',
                'container_id': '',
            }))
    except ImportError:
        pass

    # Also detect HID-only / BOOTSEL USB devices via ioreg if present
    try:
        r = subprocess.run(['ioreg', '-p', 'IOUSB', '-l', '-w', '0'], capture_output=True, text=True, timeout=3)
        if r.returncode == 0:
            seen = {(d.get('vid'), d.get('pid'), d.get('serial')) for d in results}
            cur = {}
            for line in r.stdout.splitlines():
                if '+-o ' in line:
                    if cur.get('vid') is not None and cur.get('pid') is not None:
                        key = (cur['vid'], cur['pid'], cur.get('serial', ''))
                        if key not in seen:
                            c = classify(cur)
                            if c['family'] != 'unknown':
                                results.append(c)
                                seen.add(key)
                    cur = {'ports': [], 'port': None, 'interface_names': [], 'has_hid': False, 'location': '', 'container_id': ''}
                elif '"idVendor" =' in line:
                    cur['vid'] = int(line.split('=', 1)[1].strip())
                elif '"idProduct" =' in line:
                    cur['pid'] = int(line.split('=', 1)[1].strip())
                elif '"bcdDevice" =' in line:
                    cur['rev'] = int(line.split('=', 1)[1].strip())
                elif '"USB Product Name" =' in line:
                    cur['product'] = line.split('=', 1)[1].strip().strip('"')
                    cur['description'] = cur['product']
                elif '"USB Vendor Name" =' in line:
                    cur['manufacturer'] = line.split('=', 1)[1].strip().strip('"')
                elif '"USB Serial Number" =' in line:
                    cur['serial'] = line.split('=', 1)[1].strip().strip('"')
            if cur.get('vid') is not None and cur.get('pid') is not None:
                key = (cur['vid'], cur['pid'], cur.get('serial', ''))
                if key not in seen:
                    c = classify(cur)
                    if c['family'] != 'unknown':
                        results.append(c)
    except Exception:
        pass
    return results


def enumerate_usb() -> list:
    """Enumerate connected USB MCU boards, bootloaders (HID/BOOTSEL), and USB serial ports."""
    if os.name == 'nt':
        try:
            return _enumerate_windows()
        except Exception:
            return _enumerate_windows_serialcomm_fallback()
    if sys.platform.startswith('linux'):
        return _enumerate_linux()
    if sys.platform == 'darwin':
        return _enumerate_macos()
    return []


if __name__ == '__main__':
    import json
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    print(json.dumps(enumerate_usb(), ensure_ascii=False, indent=2))

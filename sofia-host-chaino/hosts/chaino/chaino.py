"""Compile a SofiaScript program (.sf -> .sfc) and upload/run it on a Chaino RP2040 board over USB CDC.

Usage:
    python chaino.py [--port COM3] main.sf                  compile, upload to Flash A/B slot, run & monitor
    python chaino.py --sim [--board hana|pico] main.sf      run against local PC Chaino simulator
    python chaino.py --status [--json]                      check Chaino USB connection (Sofia CDC / BOOTSEL)
    python chaino.py --flash-uf2 [--board hana|pico] [--uf2 FILE] [--json]
    python chaino.py --scan-i2c [--port COM3 | --sim] [--json]
    python chaino.py --set-addr [TARGET:]NEW_ADDR [--port COM3 | --sim] [--json]
    python chaino.py --bootsel [--port COM3]                reboot connected Chaino into BOOTSEL mode
    python chaino.py --info [--port COM3 | --sim]           query board INFO & firmware limits
    python chaino.py --stop [--port COM3 | --sim]           interrupt running script on board
    python chaino.py --erase [--port COM3 | --sim]          erase Flash bytecode slots
    python chaino.py --ports                                list detected serial COM ports
    python chaino.py --boards [--json]                      list identified USB boards
    python chaino.py --hostlist FILE                        write hostlist.txt to FILE (IDE completion/compiler)
"""
import ctypes
import json
import os
import shutil
import signal
import string
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import sofia_usbid  # noqa: E402

# Protocol constants (must match firmware/rp_proto.h)
PKT_HELLO          = 0x01
PKT_INFO           = 0x02
PKT_GET_HOSTLIST   = 0x03
PKT_HOSTLIST_CHUNK = 0x04
PKT_STOP           = 0x05
PKT_UPLOAD_BEGIN   = 0x06
PKT_UPLOAD_CHUNK   = 0x07
PKT_UPLOAD_COMMIT  = 0x08
PKT_RUN            = 0x09
PKT_ERASE_SLOT     = 0x0A
PKT_BOOTSEL        = 0x0B
PKT_CHAIN_SCAN     = 0x0C
PKT_CHAIN_SET_ADDR = 0x0D
PKT_ACK            = 0x10
PKT_NACK           = 0x11
PKT_STDOUT         = 0x20
PKT_STATUS         = 0x21
PKT_ERROR          = 0x22
PKT_CHAIN_RESULT   = 0x23

HELLO_FLAG_INFO_EXT = 0x01

STATE_NAMES = {0: 'IDLE', 1: 'RUNNING', 2: 'OOM', 3: 'ERROR', 4: 'SAFE', 5: 'SLAVE', 6: 'LOADING', 7: 'STOPPING'}
ERR_CLEANUP = 6
ERR_LOCAL_CLEANUP = 7
EXIT_CLEANUP_WARN = 3
ERR_NAMES = {
    1: 'RUNTIME_ERROR',
    2: 'STOPPED',
    3: 'LOAD_OOM',
    4: 'HARDFAULT',
    5: 'UPLOAD_ERROR',
    6: 'REMOTE_CLEANUP_FAILED',
    7: 'LOCAL_CLEANUP_FAILED',
}

SLOT_FLAG_AUTORUN = 1
CHUNK_DATA_MAX = 480


def _find_core():
    env = os.environ.get('SOFIA_SCRIPT_DIR')
    if env:
        return os.path.normpath(env)
    d = HERE
    for _ in range(6):
        d = os.path.dirname(d)
        for cand in (os.path.join(d, 'sofia-script'), d):
            if os.path.isdir(os.path.join(cand, '1-bytecode')):
                return os.path.normpath(cand)
    return os.path.normpath(os.path.join(HERE, '..', '..', '..', 'sofia-script'))


SOFIA = _find_core()
COMPILER = os.path.join(SOFIA, '1-bytecode', 'run.py')
_EXE = '.exe' if os.name == 'nt' else ''
SIM_EXE = os.path.join(HERE, 'build', 'sim_chaino' + _EXE)
SIM_HANA_EXE = os.path.join(HERE, 'build', 'sim_chaino_hana' + _EXE)
SIM_OLED_EXE = os.path.join(HERE, 'build', 'sim_chaino_oled' + _EXE)
DEFAULT_HOSTLIST = os.path.join(HERE, 'hostlist.txt')
DEFAULT_LIB_DIR = os.path.join(HERE, 'lib')
DEFAULT_UF2_HANA = os.path.join(HERE, 'build', 'sofia-chaino-hana.uf2')
DEFAULT_UF2_OLED = os.path.join(HERE, 'build', 'sofia-chaino-oled.uf2')
DEFAULT_UF2_PICO = os.path.join(HERE, 'build', 'sofia-chaino-pico.uf2')
DEFAULT_UF2 = DEFAULT_UF2_HANA if os.path.isfile(DEFAULT_UF2_HANA) else DEFAULT_UF2_PICO


def uf2_for_board(board: str = None) -> str:
    if board == 'pico':
        return DEFAULT_UF2_PICO
    if board == 'pico_w':
        return os.path.join(HERE, 'build', 'sofia-chaino-pico_w.uf2')
    if board == 'oled':
        return DEFAULT_UF2_OLED
    if board == 'hana':
        return DEFAULT_UF2_HANA
    return DEFAULT_UF2_HANA if os.path.isfile(DEFAULT_UF2_HANA) else DEFAULT_UF2_PICO


# ---------------- COBS & Frame Codec ----------------

def cobs_encode(data: bytes) -> bytes:
    out = bytearray()
    code_idx = 0
    out.append(0)
    code = 1
    for b in data:
        if b == 0:
            out[code_idx] = code
            code = 1
            code_idx = len(out)
            out.append(0)
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code = 1
                code_idx = len(out)
                out.append(0)
    out[code_idx] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    if not data:
        raise ValueError('empty COBS frame')
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        code = data[i]
        i += 1
        if code == 0 or i + (code - 1) > n:
            raise ValueError('malformed COBS frame')
        out.extend(data[i:i + code - 1])
        i += code - 1
        if code < 0xFF and i < n:
            out.append(0)
    return bytes(out)


def encode_frame(pkt_type: int, seq: int, payload: bytes = b'') -> bytes:
    hdr = struct.pack('<BBH', pkt_type, seq & 0xFF, len(payload))
    body = hdr + payload
    crc = zlib.crc32(body) & 0xFFFFFFFF
    raw = body + struct.pack('<I', crc)
    return cobs_encode(raw) + b'\x00'


def decode_frame(cobs_bytes: bytes):
    raw = cobs_decode(cobs_bytes)
    if len(raw) < 8:
        raise ValueError('short frame')
    pkt_type, seq, plen = struct.unpack('<BBH', raw[:4])
    if plen + 8 != len(raw):
        raise ValueError('frame length mismatch')
    got_crc = struct.unpack('<I', raw[4 + plen:8 + plen])[0]
    calc_crc = zlib.crc32(raw[:4 + plen]) & 0xFFFFFFFF
    if got_crc != calc_crc:
        raise ValueError(f'frame CRC mismatch (got 0x{got_crc:08X}, calc 0x{calc_crc:08X})')
    return pkt_type, seq, raw[4:4 + plen]


# ---------------- Serial & USB Board Detection ----------------

def parse_info_payload(p: bytes, port: str = None) -> dict:
    """Parse PKT_INFO payload (supports v0.2.0 format and forward-compatible NUL+TLV extension)."""
    if len(p) < 44:
        raise RuntimeError('Malformed INFO packet')
    sfc_ver, state, slot = struct.unpack('<HBb', p[0:4])
    vm_pool, max_loadable, slot_max, host_hash, fault_pc, fault_lr = struct.unpack('<IIIIII', p[4:28])
    board_id = p[28:44].decode('ascii', errors='replace')
    tail = p[44:]
    tlv_fields = {}
    if b'\x00' in tail:
        nul = tail.index(0)
        fw_ver = tail[:nul].decode('utf-8', errors='replace')
        ext = tail[nul + 1:]
        pos = 0
        parsed = {}
        ok_tlv = True
        while pos < len(ext):
            if pos + 2 > len(ext):
                ok_tlv = False
                break
            tag = ext[pos]
            tlen = ext[pos + 1]
            pos += 2
            if pos + tlen > len(ext):
                ok_tlv = False
                break
            val = ext[pos:pos + tlen]
            pos += tlen
            if tag == 0x01:
                parsed['host_id'] = val.decode('utf-8', errors='replace')
            elif tag == 0x02:
                parsed['chip'] = val.decode('utf-8', errors='replace')
            elif tag == 0x03:
                parsed['board'] = val.decode('utf-8', errors='replace')
            elif tag == 0x04 and tlen >= 1:
                parsed['proto_ver'] = val[0]
            elif tag == 0x05 and tlen >= 1:
                parsed['role'] = 'slave' if val[0] == 1 else 'master'
            elif tag == 0x06 and tlen >= 1:
                parsed['chain_addr'] = val[0]
                parsed['chain_addr_hex'] = f'0x{val[0]:02X}'
            elif tag == 0x07 and tlen >= 1:
                parsed['saved_addr'] = val[0]
                parsed['saved_addr_hex'] = f'0x{val[0]:02X}'
            elif tag == 0x08 and tlen >= 72:
                fields = ('mem_used', 'mem_peak', 'largest_free', 'pin_drops',
                          'uart0_drops', 'uart1_drops', 'stdout_drops', 'tx_errors',
                          'stack0', 'stack1', 'pwm_mask', 'pio_mask', 'pio_words', 'last_error')
                diag = dict(zip(fields, struct.unpack_from('<8I2H4B', val)))
                diag.update(owners=list(val[40:70]), local_warnings=val[70], remote_warnings=val[71])
                parsed['diagnostics'] = diag
        if ok_tlv:
            tlv_fields = parsed
    else:
        fw_ver = tail.decode('utf-8', errors='replace')

    info = {
        'sfc_format_ver': sfc_ver,
        'state': STATE_NAMES.get(state, str(state)),
        'active_slot': slot,
        'vm_pool_bytes': vm_pool,
        'max_loadable_sfc_bytes': max_loadable,
        'slot_max_bytes': slot_max,
        'host_api_hash': host_hash,
        'fault_pc': fault_pc,
        'fault_lr': fault_lr,
        'board_id': board_id,
        'fw_version': fw_ver,
    }
    if port is not None:
        info['port'] = port
    info.update(tlv_fields)
    return info


def list_usb_devices() -> list:
    """Return classified USB boards/bootloaders/serial devices without opening any serial port."""
    return sofia_usbid.enumerate_usb()


def list_serial_ports():
    """Return list of (port_name, description) tuples (enriched with USB board classification)."""
    devices = list_usb_devices()
    ports = []
    seen = set()
    for dev in devices:
        label = dev.get('label') or dev.get('description') or ''
        vid_hex = dev.get('vid_hex') or ''
        pid_hex = dev.get('pid_hex') or ''
        desc = f'{label} [{vid_hex}:{pid_hex}]' if (vid_hex and pid_hex) else label
        for p in dev.get('ports') or ():
            if p and p not in seen:
                seen.add(p)
                ports.append((p, desc))
    return sorted(ports, key=lambda item: (len(item[0]), item[0]))


def scan_uf2_drives():
    """Scan mounted UF2 mass-storage drives and parse INFO_UF2.TXT accurately (RP2040 vs RP2350)."""
    found = []
    candidates = []
    if os.name == 'nt':
        mask = ctypes.windll.kernel32.GetLogicalDrives()
        for idx, letter in enumerate(string.ascii_uppercase):
            if not (mask & (1 << idx)):
                continue
            root = f'{letter}:\\'
            dtype = ctypes.windll.kernel32.GetDriveTypeW(root)
            if dtype in (2, 3):  # DRIVE_REMOVABLE (2) or DRIVE_FIXED (3, some USB bridges)
                candidates.append(root)
    else:
        for base in ('/media', '/mnt', '/Volumes'):
            if os.path.isdir(base):
                for entry in os.listdir(base):
                    p = os.path.join(base, entry)
                    if os.path.isdir(p):
                        candidates.append(p)
                        for sub in os.listdir(p) if base == '/media' else []:
                            sp = os.path.join(p, sub)
                            if os.path.isdir(sp):
                                candidates.append(sp)

    for root in candidates:
        info_file = os.path.join(root, 'INFO_UF2.TXT')
        try:
            if not os.path.isfile(info_file):
                continue
            with open(info_file, 'r', encoding='utf-8', errors='replace') as f:
                text = f.read(1024)
            meta = sofia_usbid.parse_info_uf2(text)
            if meta['family'] != 'unknown':
                found.append({
                    'drive': root,
                    'info_uf2': text.strip(),
                    'family': meta['family'],
                    'chip': meta['chip'],
                    'is_rp2040': meta['is_rp2040'],
                    'board_id': meta['board_id'],
                    'model': meta['model'],
                })
        except OSError:
            continue
    return found


def find_bootsel_drives():
    """Detect mounted RP2040 BOOTSEL UF2 mass-storage drives (Board-ID: RPI-RP2; excludes RP2350)."""
    return [d for d in scan_uf2_drives() if d.get('is_rp2040')]


def _open_raw_serial(port: str, timeout: float = 0.05):
    try:
        import serial  # noqa: F401
        return PySerialTransport(port, timeout=timeout)
    except ImportError:
        if os.name != 'nt':
            raise RuntimeError('pyserial is required on non-Windows platforms: pip install pyserial')
        return Win32SerialTransport(port, timeout=timeout)


def _probe_sofia_port_ex(port: str, timeout: float = 0.45):
    """Open `port` and send PKT_HELLO. Returns (info_dict, err_kind, err_msg)."""
    tx = None
    try:
        try:
            tx = _open_raw_serial(port, timeout=0.05)
        except Exception as e:
            return None, 'busy', str(e)
        client = Rp2040Client(tx)
        seq = client.send(PKT_HELLO, bytes([HELLO_FLAG_INFO_EXT]))
        _, _, p = client.wait_for({PKT_INFO}, seq=seq, timeout=timeout)
        info = parse_info_payload(p, port=port)
        return info, None, ''
    except Exception as e:
        return None, 'no_response', str(e)
    finally:
        if tx is not None:
            try:
                tx.close()
            except Exception:
                pass


def probe_sofia_port(port: str, timeout: float = 0.45):
    """Try opening `port` and sending PKT_HELLO. Returns info dict if Sofia RP2040 responds, else None."""
    info, _, _ = _probe_sofia_port_ex(port, timeout=timeout)
    return info


def _summarize_devices(devs: list) -> str:
    parts = []
    for d in devs:
        lbl = d.get('label') or d.get('family') or '알 수 없는 장치'
        ps = d.get('ports') or []
        if ps:
            parts.append(f'{lbl} ({", ".join(ps)})')
        elif d.get('drive'):
            parts.append(f'{lbl} ({d["drive"]})')
        else:
            parts.append(lbl)
    return ', '.join(parts)


def detect_rp2040_status(preferred_port: str = None, uf2_path: str = None):
    """Inspect USB for RP2040 (Sofia CDC / BOOTSEL) and classify other boards (ESP32, Teensy, bridges)
    without opening non-Sofia serial ports."""
    uf2_file = uf2_path or DEFAULT_UF2
    uf2_exists = os.path.isfile(uf2_file)
    uf2_size = os.path.getsize(uf2_file) if uf2_exists else 0

    all_uf2 = scan_uf2_drives()
    bootsel = [d for d in all_uf2 if d.get('is_rp2040')]
    rp2350_bootsel = [d for d in all_uf2 if d.get('family') == 'rp2350']

    raw_devices = list_usb_devices()
    devices = []
    for d in raw_devices:
        entry = dict(d)
        entry['probed'] = False
        entry['probe_error'] = None
        devices.append(entry)

    # Also surface RP2350 UF2 drive if not already represented by a USB BOOTSEL entry
    has_rp2350_usb = any(d.get('family') == 'rp2350' for d in devices)
    for drv in rp2350_bootsel:
        if not has_rp2350_usb:
            devices.append({
                'instance_id': f'UF2:{drv["drive"]}',
                'vid': 0x2E8A, 'pid': 0x000F, 'rev': None,
                'vid_hex': '2E8A', 'pid_hex': '000F', 'rev_hex': '',
                'serial': '', 'manufacturer': 'Raspberry Pi',
                'product': drv.get('model') or 'RP2350',
                'description': drv.get('board_id') or 'RP2350',
                'interface_names': [], 'ports': [], 'port': None,
                'drive': drv['drive'], 'has_hid': False, 'location': '', 'container_id': '',
                'family': 'rp2350', 'chip': 'rp2350', 'host_id': None,
                'mode': 'bootsel', 'confidence': 'exact',
                'label': 'RP2350 (BOOTSEL)',
                'reason': f'INFO_UF2.TXT Board-ID: {drv.get("board_id") or "RP2350"} (RP2040 아님)',
                'probed': False, 'probe_error': None,
            })

    usb_ports = []
    for d in devices:
        for p in d.get('ports') or ():
            usb_ports.append((p, d.get('label') or d.get('description') or ''))

    # Decide which ports are allowed to receive PKT_HELLO:
    #   - Explicit preferred_port (user opt-in)
    #   - Devices matching Sofia RP2040 USB identity (VID:PID + SofiaScript string/serial)
    # NEVER auto-probe ESP32, Teensy, external UART bridges (CP2102/CH340/FTDI), or unknown ports!
    probe_targets = []  # (port, device_entry_or_None)
    pref_upper = preferred_port.strip().upper() if preferred_port else None

    if pref_upper:
        matched_dev = next((d for d in devices if pref_upper in [p.upper() for p in (d.get('ports') or ())]), None)
        probe_targets.append((preferred_port.strip(), matched_dev))

    for d in devices:
        if sofia_usbid.is_sofia_identity(d, 'rp2040'):
            for p in d.get('ports') or ():
                if not any(tp.upper() == p.upper() for tp, _ in probe_targets):
                    probe_targets.append((p, d))

    sofia_boards = []
    busy_sofia = []
    wrong_host_info = None

    for p, dev_entry in probe_targets:
        info, err_kind, err_msg = _probe_sofia_port_ex(p)
        if dev_entry is not None:
            dev_entry['probed'] = True
            if err_kind:
                dev_entry['probe_error'] = err_kind
        if info is not None:
            # Guard against future Sofia firmware running on a different host_id
            h_id = info.get('host_id')
            if h_id and h_id not in ('chaino', 'rp2040'):
                wrong_host_info = info
                if dev_entry is not None:
                    dev_entry['host_id'] = h_id
                    dev_entry['family'] = h_id
                    dev_entry['label'] = f'{h_id.upper()} (Sofia 펌웨어)'
                continue
            if dev_entry is not None:
                dev_entry['board_id'] = info.get('board_id')
                dev_entry['fw_version'] = info.get('fw_version')
            sofia_boards.append((info, dev_entry))
        elif err_kind == 'busy' and (dev_entry is not None and sofia_usbid.is_sofia_identity(dev_entry, 'rp2040')):
            busy_sofia.append((p, dev_entry, err_msg))

    rp2040_other = [
        d for d in devices
        if d.get('family') == 'rp2040' and d.get('mode') not in ('sofia', 'bootsel')
    ]
    rp2040_usb_bootsel = [
        d for d in devices
        if d.get('family') == 'rp2040' and d.get('mode') == 'bootsel'
    ]
    foreign_devs = [
        d for d in devices
        if d.get('family') in ('esp32', 'teensy', 'rp2350')
    ]
    bridge_devs = [
        d for d in devices
        if d.get('family') == 'uart_bridge'
    ]
    unknown_devs = [
        d for d in devices
        if d.get('family') == 'unknown' and d.get('ports')
    ]

    base = {
        'uf2_path': uf2_file,
        'uf2_ready': uf2_exists,
        'uf2_size': uf2_size,
        'ports': [{'port': d, 'description': desc} for d, desc in usb_ports],
        'bootsel_drives': bootsel,
        'devices': devices,
        'foreign_boards': [d.get('label') for d in foreign_devs if d.get('label')],
    }

    if sofia_boards:
        sofia_info, dev_entry = sofia_boards[0]
        extra = f' (외 {len(sofia_boards) - 1}대 추가 감지)' if len(sofia_boards) > 1 else ''
        base.update({
            'status': 'sofia',
            'status_detail': 'sofia',
            'connected': True,
            'port': sofia_info['port'],
            'info': sofia_info,
            'sofia_ports': [inf['port'] for inf, _ in sofia_boards],
            'location': (dev_entry or {}).get('location', ''),
            'message': f"Chaino Sofia 펌웨어 연결됨 ({sofia_info['port']}, fw {sofia_info['fw_version']}, 상태: {sofia_info['state']}){extra}",
        })
        return base

    if bootsel:
        drv = bootsel[0]['drive']
        multi_note = f' (BOOTSEL 드라이브 {len(bootsel)}개 감지됨)' if len(bootsel) > 1 else ''
        base.update({
            'status': 'bootsel',
            'status_detail': 'bootsel',
            'connected': True,
            'drive': drv,
            'info_uf2': bootsel[0]['info_uf2'],
            'message': f"RP2040 BOOTSEL 드라이브 감지됨 ({drv}) — Sofia 펌웨어(.uf2)를 저장할 수 있습니다.{multi_note}",
        })
        return base

    if busy_sofia:
        p, _, err_msg = busy_sofia[0]
        base.update({
            'status': 'serial_other',
            'status_detail': 'busy',
            'connected': False,
            'port': p,
            'message': f"RP2040 Sofia 펌웨어({p})가 감지되었지만 포트가 다른 프로그램에서 사용 중이거나 접근할 수 없습니다.",
        })
        return base

    if rp2040_usb_bootsel:
        base.update({
            'status': 'serial_other',
            'status_detail': 'bootsel_unmounted',
            'connected': False,
            'message': "RP2040 BOOTSEL USB 장치가 감지되었지만 드라이브(RPI-RP2)가 아직 마운트되지 않았습니다. 잠시 후 다시 확인해 주세요.",
        })
        return base

    if rp2040_other:
        summary = _summarize_devices(rp2040_other)
        base.update({
            'status': 'serial_other',
            'status_detail': 'rp2040_other_fw',
            'connected': False,
            'message': f"RP2040 보드({summary})가 감지되었지만 Sofia 펌웨어가 설치되어 있지 않습니다. BOOTSEL 모드로 펌웨어를 저장해 주세요.",
        })
        return base

    if wrong_host_info is not None:
        base.update({
            'status': 'serial_other',
            'status_detail': 'foreign',
            'connected': False,
            'message': f"지정한 포트({wrong_host_info.get('port')})는 RP2040이 아니라 Sofia {wrong_host_info.get('host_id')} 보드입니다.",
        })
        return base

    if foreign_devs:
        summary = _summarize_devices(foreign_devs)
        base.update({
            'status': 'serial_other',
            'status_detail': 'foreign',
            'connected': False,
            'message': f"RP2040 보드는 감지되지 않았고, 다른 보드가 연결되어 있습니다: {summary}.",
        })
        return base

    if bridge_devs:
        summary = _summarize_devices(bridge_devs)
        base.update({
            'status': 'serial_other',
            'status_detail': 'uart_bridge',
            'connected': False,
            'message': f"RP2040은 감지되지 않았습니다. 외장 USB-UART 브리지({summary})가 연결되어 있습니다(ESP32/Arduino 등 보드 미확인 — 자동 리셋 방지를 위해 포트를 열지 않았습니다).",
        })
        return base

    if unknown_devs:
        summary = _summarize_devices(unknown_devs)
        base.update({
            'status': 'serial_other',
            'status_detail': 'unknown',
            'connected': False,
            'message': f"시리얼 포트({summary})가 감지되었지만 RP2040 보드로 식별되지 않았습니다. BOOTSEL 모드로 RP2040을 연결해 주세요.",
        })
        return base

    base.update({
        'status': 'disconnected',
        'status_detail': 'disconnected',
        'connected': False,
        'message': "연결된 RP2040 보드가 없습니다. USB로 연결하거나 BOOTSEL 버튼을 누른 채 연결해 주세요.",
    })
    return base


def flash_uf2_to_rp2040(uf2_path: str = None, preferred_port: str = None):
    """Flash sofia-rp2040.uf2 onto RP2040 (auto-reboots Sofia firmware into BOOTSEL if needed).

    Safety guarantees:
    - Never writes an RP2040 UF2 onto an RP2350 BOOTSEL drive.
    - Refuses to guess when multiple ambiguous BOOTSEL drives are mounted.
    - Tracks pre-reboot board_id / drive set so a different Sofia board cannot spoof readiness.
    """
    uf2_file = uf2_path or DEFAULT_UF2
    if not os.path.isfile(uf2_file):
        return {
            'ok': False,
            'stage': 'no_uf2',
            'uf2_path': uf2_file,
            'message': f"펌웨어 파일이 없습니다: {uf2_file}\n먼저 python build.py --uf2 로 펌웨어를 빌드해 주세요.",
        }

    all_uf2 = scan_uf2_drives()
    bootsel = [d for d in all_uf2 if d.get('is_rp2040')]
    rp2350_drives = [d for d in all_uf2 if d.get('family') == 'rp2350']
    rebooted_from_sofia = False
    expected_board_id = None
    target_drive = None

    # If preferred_port is given, target that Sofia board explicitly rather than grabbing an unrelated BOOTSEL drive
    if preferred_port or not bootsel:
        st = detect_rp2040_status(preferred_port=preferred_port, uf2_path=uf2_file)
        if st['status'] == 'sofia' and (not preferred_port or st.get('port', '').upper() == preferred_port.strip().upper()):
            port = st['port']
            expected_board_id = (st.get('info') or {}).get('board_id')
            before_drives = {d['drive'] for d in bootsel}
            tx = None
            try:
                tx = _open_raw_serial(port, timeout=0.05)
                client = Rp2040Client(tx)
                # Confirm board identity on the same open handle before sending BOOTSEL
                live_info = client.hello()
                if live_info.get('host_id') and live_info['host_id'] not in ('chaino', 'rp2040'):
                    return {
                        'ok': False,
                        'stage': 'wrong_board',
                        'uf2_path': uf2_file,
                        'message': f"포트 {port}는 Chaino RP2040이 아닌 {live_info['host_id']} 보드입니다.",
                    }
                expected_board_id = live_info.get('board_id') or expected_board_id
                seq = client.send(PKT_BOOTSEL)
                try:
                    client.wait_for({PKT_ACK}, seq=seq, timeout=1.5)
                except TimeoutError:
                    pass
                rebooted_from_sofia = True
            except Exception as e:
                if preferred_port:
                    return {
                        'ok': False,
                        'stage': 'port_error',
                        'uf2_path': uf2_file,
                        'message': f"지정한 포트({port})에서 BOOTSEL 재부팅에 실패했습니다: {e}",
                    }
            finally:
                if tx is not None:
                    try:
                        tx.close()
                    except Exception:
                        pass
            if rebooted_from_sofia:
                deadline = time.monotonic() + 8.0
                while time.monotonic() < deadline:
                    now_bootsel = find_bootsel_drives()
                    new_drives = [d for d in now_bootsel if d['drive'] not in before_drives]
                    if len(new_drives) == 1:
                        bootsel = new_drives
                        target_drive = new_drives[0]['drive']
                        break
                    if len(new_drives) > 1:
                        return {
                            'ok': False,
                            'stage': 'ambiguous_bootsel',
                            'uf2_path': uf2_file,
                            'drives': [d['drive'] for d in new_drives],
                            'message': f"새 RP2040 BOOTSEL 드라이브가 여러 개({', '.join(d['drive'] for d in new_drives)}) 감지되어 안전을 위해 중단했습니다. 한 대만 연결해 주세요.",
                        }
                    if not before_drives and len(now_bootsel) == 1:
                        bootsel = now_bootsel
                        target_drive = now_bootsel[0]['drive']
                        break
                    time.sleep(0.25)
                if target_drive is None:
                    return {
                        'ok': False,
                        'stage': 'need_bootsel',
                        'uf2_path': uf2_file,
                        'message': f"{port} 보드의 새 RP2040 BOOTSEL 드라이브를 확인하지 못했습니다. 다른 보드 보호를 위해 복사를 중단했습니다.",
                    }
        elif preferred_port:
            return {
                'ok': False,
                'stage': 'port_not_sofia',
                'uf2_path': uf2_file,
                'message': f"지정한 포트({preferred_port})에서 Sofia RP2040 응답을 확인하지 못해 펌웨어 저장을 중단했습니다.",
            }

    if target_drive is None:
        if not bootsel:
            if rp2350_drives:
                drvs = ', '.join(d['drive'] for d in rp2350_drives)
                return {
                    'ok': False,
                    'stage': 'wrong_board',
                    'uf2_path': uf2_file,
                    'message': (
                        f"RP2350 BOOTSEL 드라이브({drvs})가 감지되었습니다.\n"
                        "sofia-rp2040.uf2는 RP2040 전용 펌웨어이므로 RP2350에 저장할 수 없습니다."
                    ),
                }
            return {
                'ok': False,
                'stage': 'need_bootsel',
                'uf2_path': uf2_file,
                'message': (
                    "RP2040 BOOTSEL 드라이브(RPI-RP2)를 찾지 못했습니다.\n"
                    "1) RP2040의 BOOTSEL 버튼을 누른 상태에서 USB 케이블을 연결해 주세요.\n"
                    "2) RPI-RP2 드라이브가 나타나면 다시 [펌웨어 저장]을 눌러 주세요."
                ),
            }
        if len(bootsel) > 1:
            drvs = ', '.join(d['drive'] for d in bootsel)
            return {
                'ok': False,
                'stage': 'ambiguous_bootsel',
                'uf2_path': uf2_file,
                'drives': [d['drive'] for d in bootsel],
                'message': (
                    f"RP2040 BOOTSEL 드라이브가 {len(bootsel)}개({drvs}) 동시에 연결되어 있습니다.\n"
                    "잘못된 보드에 기록되는 것을 막기 위해 대상 RP2040 한 대만 연결한 뒤 다시 시도해 주세요."
                ),
            }
        target_drive = bootsel[0]['drive']

    drive = target_drive
    uf2_size = os.path.getsize(uf2_file)
    dst = os.path.join(drive, os.path.basename(uf2_file))
    try:
        with open(uf2_file, 'rb') as src_f, open(dst, 'wb') as dst_f:
            shutil.copyfileobj(src_f, dst_f, length=64 * 1024)
            dst_f.flush()
            try:
                os.fsync(dst_f.fileno())
            except OSError:
                pass
    except OSError as e:
        return {
            'ok': False,
            'stage': 'copy_failed',
            'drive': drive,
            'message': f"펌웨어 복사 실패 ({dst}): {e}",
        }

    # Wait up to 8s for the flashed RP2040 to reboot out of BOOTSEL and enumerate as Sofia USB CDC
    # (detect_rp2040_status only probes Sofia RP2040 USB identities, so other boards are never reset)
    deadline = time.monotonic() + 8.0
    sofia_info = None
    time.sleep(1.0)
    while time.monotonic() < deadline:
        st = detect_rp2040_status(uf2_path=uf2_file)
        if st['status'] == 'sofia':
            # If we knew the board_id before reboot, verify the SAME board came back!
            if expected_board_id:
                matched = None
                for dev in st.get('devices') or ():
                    if dev.get('board_id') == expected_board_id and dev.get('port'):
                        matched = probe_sofia_port(dev['port']) if st['info'].get('board_id') != expected_board_id else st['info']
                        break
                if matched is not None and matched.get('board_id') == expected_board_id:
                    sofia_info = matched
                    break
            else:
                sofia_info = st['info']
                break
        time.sleep(0.35)

    if sofia_info is not None:
        return {
            'ok': True,
            'stage': 'ready',
            'drive': drive,
            'uf2_size': uf2_size,
            'port': sofia_info['port'],
            'info': sofia_info,
            'message': f"Sofia 펌웨어 저장 완료! ({uf2_size:,} bytes → {drive}, 재부팅 후 {sofia_info['port']} 연결 확인)",
        }
    return {
        'ok': True,
        'stage': 'copied_waiting_usb',
        'drive': drive,
        'uf2_size': uf2_size,
        'message': f"Sofia 펌웨어 복사 완료 ({uf2_size:,} bytes → {drive}). 보드 재부팅 중입니다 — 잠시 후 [연결 확인]을 눌러 주세요.",
    }


class Win32SerialTransport:
    """Zero-dependency Windows COM port transport via kernel32 ctypes."""

    def __init__(self, port: str, baud: int = 115200, timeout: float = 0.05):
        k32 = ctypes.windll.kernel32
        self._k32 = k32
        dev = port if port.startswith('\\\\.\\') else f'\\\\.\\{port}'
        GENERIC_RW = 0xC0000000
        OPEN_EXISTING = 3
        h = k32.CreateFileW(dev, GENERIC_RW, 0, None, OPEN_EXISTING, 0, None)
        if h in (0, -1, 0xFFFFFFFF, 0xFFFFFFFFFFFFFFFF):
            raise OSError(f'Cannot open serial port {port} (Win32 error {ctypes.GetLastError()})')
        self._h = h

        class DCB(ctypes.Structure):
            _fields_ = [
                ('DCBlength', ctypes.c_uint32), ('BaudRate', ctypes.c_uint32),
                ('fBitFields', ctypes.c_uint32), ('wReserved', ctypes.c_uint16),
                ('XonLim', ctypes.c_uint16), ('XoffLim', ctypes.c_uint16),
                ('ByteSize', ctypes.c_uint8), ('Parity', ctypes.c_uint8),
                ('StopBits', ctypes.c_uint8), ('XonChar', ctypes.c_char),
                ('XoffChar', ctypes.c_char), ('ErrorChar', ctypes.c_char),
                ('EofChar', ctypes.c_char), ('EvtChar', ctypes.c_char),
                ('wReserved1', ctypes.c_uint16),
            ]

        class COMMTIMEOUTS(ctypes.Structure):
            _fields_ = [
                ('ReadIntervalTimeout', ctypes.c_uint32),
                ('ReadTotalTimeoutMultiplier', ctypes.c_uint32),
                ('ReadTotalTimeoutConstant', ctypes.c_uint32),
                ('WriteTotalTimeoutMultiplier', ctypes.c_uint32),
                ('WriteTotalTimeoutConstant', ctypes.c_uint32),
            ]

        dcb = DCB()
        dcb.DCBlength = ctypes.sizeof(DCB)
        k32.GetCommState(h, ctypes.byref(dcb))
        dcb.BaudRate = baud
        dcb.ByteSize = 8
        dcb.Parity = 0
        dcb.StopBits = 0
        # Enable binary mode + DTR (TinyUSB tud_cdc_connected() checks DTR!)
        dcb.fBitFields = (dcb.fBitFields & ~0x30) | 0x01 | 0x10
        k32.SetCommState(h, ctypes.byref(dcb))
        k32.EscapeCommFunction(h, 5)  # SETDTR
        k32.EscapeCommFunction(h, 3)  # SETRTS

        to = COMMTIMEOUTS()
        ms = max(1, int(timeout * 1000))
        to.ReadIntervalTimeout = ms
        to.ReadTotalTimeoutMultiplier = 0
        to.ReadTotalTimeoutConstant = ms
        to.WriteTotalTimeoutMultiplier = 0
        to.WriteTotalTimeoutConstant = 2000
        k32.SetCommTimeouts(h, ctypes.byref(to))
        k32.PurgeComm(h, 0x000F)

    def write(self, data: bytes):
        written = ctypes.c_uint32(0)
        ok = self._k32.WriteFile(self._h, data, len(data), ctypes.byref(written), None)
        if not ok:
            raise OSError(f'Serial write failed (Win32 error {ctypes.GetLastError()})')

    def read_some(self, max_bytes: int = 256) -> bytes:
        buf = ctypes.create_string_buffer(max_bytes)
        got = ctypes.c_uint32(0)
        ok = self._k32.ReadFile(self._h, buf, max_bytes, ctypes.byref(got), None)
        if not ok:
            return b''
        return buf.raw[:got.value]

    def close(self):
        if self._h is not None:
            self._k32.CloseHandle(self._h)
            self._h = None


class PySerialTransport:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 0.05):
        import serial
        self._s = serial.Serial(port, baudrate=baud, timeout=timeout, dsrdtr=True)
        self._s.dtr = True
        self._s.reset_input_buffer()

    def write(self, data: bytes):
        self._s.write(data)
        self._s.flush()

    def read_some(self, max_bytes: int = 256) -> bytes:
        return self._s.read(max_bytes)

    def close(self):
        self._s.close()


class SimTransport:
    """Runs firmware/sim_chaino (or sim_chaino_hana) subprocess over binary pipes."""

    def __init__(self, flash_path: str = None, board: str = 'pico', role: str = 'master',
                 addr: int = None, i2c_bus: str = None, board_id: str = None, env: dict = None):
        exe = SIM_OLED_EXE if board == 'oled' else (SIM_HANA_EXE if board == 'hana' else SIM_EXE)
        if not os.path.isfile(exe):
            raise FileNotFoundError(f'Simulator not built: {exe}. Run: python build.py')
        cmd = [exe]
        if flash_path:
            cmd += ['--flash', flash_path]
        if role:
            cmd += ['--role', role]
        if addr is not None:
            cmd += ['--addr', f'0x{addr:02X}']
        if i2c_bus:
            cmd += ['--i2c-bus', i2c_bus]
        if board_id:
            cmd += ['--board-id', board_id]
        self._proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)

    def write(self, data: bytes):
        self._proc.stdin.write(data)
        self._proc.stdin.flush()

    def read_some(self, max_bytes: int = 1) -> bytes:
        # Read 1 byte at a time so blocking pipe reads return immediately on frame end (0x00)
        b = self._proc.stdout.read(1)
        return b if b else b''

    def close(self):
        try:
            self._proc.stdin.close()
        except OSError:
            pass
        try:
            self._proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self._proc.kill()


def open_transport(port: str = None, sim: bool = False, flash_path: str = None,
                   board: str = 'pico', role: str = 'master', addr: int = None, i2c_bus: str = None):
    if sim:
        return SimTransport(flash_path=flash_path, board=board, role=role, addr=addr, i2c_bus=i2c_bus)
    if not port:
        st = detect_rp2040_status()
        if st['status'] == 'sofia':
            sofia_ports = st.get('sofia_ports') or [st['port']]
            if len(sofia_ports) > 1:
                raise RuntimeError(
                    f"Chaino 보드가 {len(sofia_ports)}대({', '.join(sofia_ports)}) 연결되어 있습니다. "
                    f"--port COMx로 대상 포트를 지정해 주세요."
                )
            port = sofia_ports[0]
        elif st['status'] == 'bootsel':
            raise RuntimeError(
                f"RP2040이 BOOTSEL 모드({st['drive']})에 있습니다. "
                f"먼저 [펌웨어 저장]으로 sofia-chaino-hana.uf2 또는 sofia-chaino-pico.uf2를 저장해 주세요."
            )
        else:
            raise RuntimeError(st['message'])
    return _open_raw_serial(port)


# ---------------- Protocol Client ----------------

class Rp2040Client:
    def __init__(self, transport):
        self.tx = transport
        self._seq = 1
        self._rxbuf = bytearray()
        self._tx_lock = threading.Lock()
        self.stdout_cb = None
        self.error_cb = None
        self.status_cb = None
        self.last_scan_total = 0
        self.last_scan_truncated = False
        self.cleanup_warnings = []
        self.last_upload_cleanup_warnings = []

    def next_seq(self) -> int:
        s = self._seq
        self._seq = (self._seq + 1) & 0xFF
        return s

    def send(self, pkt_type: int, payload: bytes = b'') -> int:
        with self._tx_lock:
            seq = self.next_seq()
            self.tx.write(encode_frame(pkt_type, seq, payload))
            return seq

    def recv_frame(self, timeout: float = 3.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if b'\x00' in self._rxbuf:
                idx = self._rxbuf.index(0)
                raw = bytes(self._rxbuf[:idx])
                del self._rxbuf[:idx + 1]
                if not raw:
                    continue
                try:
                    return decode_frame(raw)
                except ValueError:
                    continue
            chunk = self.tx.read_some(256)
            if chunk:
                self._rxbuf.extend(chunk)
            else:
                time.sleep(0.002)
        return None

    def _dispatch_async(self, pkt_type: int, payload: bytes):
        if pkt_type == PKT_STDOUT and len(payload) >= 1:
            flags = payload[0]
            text = payload[1:].decode('utf-8', errors='replace')
            if self.stdout_cb:
                self.stdout_cb(text, bool(flags & 1))
            else:
                sys.stdout.write(text)
                sys.stdout.flush()
        elif pkt_type == PKT_ERROR and len(payload) >= 1:
            err_code = payload[0]
            kind = ERR_NAMES.get(err_code, f'ERR({err_code})')
            msg = payload[1:].decode('utf-8', errors='replace')
            if err_code in (ERR_CLEANUP, ERR_LOCAL_CLEANUP):
                self.cleanup_warnings.append(msg)
            if self.error_cb:
                self.error_cb(kind, msg)
            elif err_code == ERR_CLEANUP:
                print(
                    f'[chaino {kind}] {msg} — 일부 장치의 출력이 유지될 수 있습니다. '
                    f'케이블 연결을 확인하거나 슬레이브를 리셋해 주세요.',
                    file=sys.stderr, flush=True,
                )
            elif err_code == ERR_LOCAL_CLEANUP:
                print(
                    f'[chaino {kind}] {msg} — 종료 훅과 장치 출력을 확인하세요.',
                    file=sys.stderr, flush=True,
                )
            else:
                print(f'[chaino {kind}] {msg}', file=sys.stderr, flush=True)
        elif pkt_type == PKT_STATUS and len(payload) >= 10:
            st = STATE_NAMES.get(payload[0], str(payload[0]))
            slot = struct.unpack('<b', payload[1:2])[0]
            mem_used, mem_peak = struct.unpack('<II', payload[2:10])
            msg = payload[10:].decode('utf-8', errors='replace')
            if self.status_cb:
                self.status_cb(st, slot, mem_used, mem_peak, msg)

    def wait_for(self, expect_types, seq: int = None, timeout: float = 5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            rem = max(0.05, deadline - time.monotonic())
            fr = self.recv_frame(timeout=rem)
            if fr is None:
                break
            ptype, fseq, payload = fr
            if ptype in expect_types and (seq is None or fseq == seq):
                return ptype, fseq, payload
            self._dispatch_async(ptype, payload)
        raise TimeoutError(f'Timed out waiting for packet {expect_types}')

    def hello(self, ext: bool = True) -> dict:
        payload = bytes([HELLO_FLAG_INFO_EXT]) if ext else b''
        seq = self.send(PKT_HELLO, payload)
        ptype, _, p = self.wait_for({PKT_INFO}, seq=seq, timeout=3.0)
        return parse_info_payload(p)

    def chain_scan(self) -> list:
        seq = self.send(PKT_CHAIN_SCAN)
        ptype, _, p = self.wait_for({PKT_CHAIN_RESULT, PKT_NACK}, seq=seq, timeout=6.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'CHAIN_SCAN rejected: {p[2:].decode("utf-8", errors="replace")}')
        if not p:
            self.last_scan_total = 0
            self.last_scan_truncated = False
            return []
        count = p[0]
        pos = 1
        out = []
        for _ in range(count):
            if pos + 2 > len(p):
                break
            addr = p[pos]
            wlen = p[pos + 1]
            pos += 2
            who = p[pos:pos + wlen].decode('utf-8', errors='replace')
            pos += wlen
            out.append({'addr': addr, 'addr_hex': f'0x{addr:02X}', 'who': who})
        total = p[pos] if pos < len(p) else len(out)
        self.last_scan_total = max(total, len(out))
        self.last_scan_truncated = self.last_scan_total > len(out)
        return out

    def chain_set_addr(self, target_addr: int, new_addr: int) -> int:
        # BUG-05: strictly validate before packing (never mask out-of-range ints into valid addresses)
        if not isinstance(target_addr, int) or isinstance(target_addr, bool):
            raise ValueError(f'Invalid target I2C address type: {target_addr!r}')
        if not isinstance(new_addr, int) or isinstance(new_addr, bool):
            raise ValueError(f'Invalid new I2C address type: {new_addr!r}')
        if target_addr != 0 and not (0x08 <= target_addr <= 0x77):
            raise ValueError(f'Target I2C address out of range (must be 0 or 0x08..0x77, got {target_addr})')
        if not (0x08 <= new_addr <= 0x77):
            raise ValueError(f'New I2C address out of range (must be 0x08..0x77, got {new_addr})')
        seq = self.send(PKT_CHAIN_SET_ADDR, struct.pack('<BB', target_addr, new_addr))
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'CHAIN_SET_ADDR rejected: {p[2:].decode("utf-8", errors="replace")}')
        return p[1] if len(p) >= 2 else new_addr

    def module_api(self, addr=None):
        seq = self.send(0x0e, b'' if addr is None else bytes([addr]))
        kind, _, raw = self.wait_for({0x0e, PKT_NACK}, seq=seq, timeout=3.0)
        if kind == PKT_NACK:
            raise RuntimeError(raw[2:].decode('utf-8', errors='replace'))
        return raw.decode('utf-8')

    def get_hostlist(self) -> str:
        seq = self.send(PKT_GET_HOSTLIST)
        buf = bytearray()
        total = None
        while True:
            _, _, p = self.wait_for({PKT_HOSTLIST_CHUNK}, seq=seq, timeout=3.0)
            off, tot = struct.unpack('<HH', p[:4])
            data = p[4:]
            if total is None:
                total = tot
                buf = bytearray(total)
            if total == 0:
                return ''
            buf[off:off + len(data)] = data
            if off + len(data) >= total:
                return buf.decode('utf-8')

    def stop(self) -> list:
        self.cleanup_warnings.clear()
        seq = self.send(PKT_STOP)
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=4.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'STOP rejected: {p[2:].decode("utf-8", errors="replace")}')
        return list(self.cleanup_warnings)

    def erase(self, slot: int = -1):
        seq = self.send(PKT_ERASE_SLOT, struct.pack('<b', slot))
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'ERASE rejected: {p[2:].decode("utf-8", errors="replace")}')

    def bootsel(self):
        seq = self.send(PKT_BOOTSEL)
        try:
            self.wait_for({PKT_ACK}, seq=seq, timeout=2.0)
        except TimeoutError:
            pass

    def upload_sfc(self, sfc_bytes: bytes, sfc_ver: int = 4, autorun: bool = True,
                   stop_event: threading.Event = None) -> int:
        self.cleanup_warnings.clear()
        self.last_upload_cleanup_warnings = []
        crc = zlib.crc32(sfc_bytes) & 0xFFFFFFFF
        flags = SLOT_FLAG_AUTORUN if autorun else 0
        seq = self.send(PKT_UPLOAD_BEGIN, struct.pack('<IIHH', len(sfc_bytes), crc, sfc_ver, flags))
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
        if self.cleanup_warnings:
            self.last_upload_cleanup_warnings = list(self.cleanup_warnings)
        if ptype == PKT_NACK:
            raise RuntimeError(f'UPLOAD_BEGIN rejected: {p[2:].decode("utf-8", errors="replace")}')

        off = 0
        total = len(sfc_bytes)
        while off < total:
            if stop_event is not None and stop_event.is_set():
                w = self.stop()
                if w:
                    self.last_upload_cleanup_warnings.extend(w)
                raise InterruptedError('Upload stopped by host')
            chunk = sfc_bytes[off:off + CHUNK_DATA_MAX]
            seq = self.send(PKT_UPLOAD_CHUNK, struct.pack('<I', off) + chunk)
            ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
            if ptype == PKT_NACK:
                raise RuntimeError(f'UPLOAD_CHUNK failed at {off}: {p[2:].decode("utf-8", errors="replace")}')
            off += len(chunk)

        if stop_event is not None and stop_event.is_set():
            w = self.stop()
            if w:
                self.last_upload_cleanup_warnings.extend(w)
            raise InterruptedError('Upload stopped by host')
        seq = self.send(PKT_UPLOAD_COMMIT)
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'UPLOAD_COMMIT failed: {p[2:].decode("utf-8", errors="replace")}')
        return p[1] if len(p) >= 2 else 0

    def run_slot(self, slot: int = -1) -> int:
        seq = self.send(PKT_RUN, struct.pack('<b', slot))
        ptype, _, p = self.wait_for({PKT_ACK, PKT_NACK}, seq=seq, timeout=5.0)
        if ptype == PKT_NACK:
            raise RuntimeError(f'RUN rejected: {p[2:].decode("utf-8", errors="replace")}')
        return p[1] if len(p) >= 2 else 0

    def monitor_until_idle(self, stop_on_sigint: bool = True,
                           stop_event: threading.Event = None,
                           stop_seq_holder: dict = None,
                           stop_timeout: float = 2.5) -> int:
        """Stream STDOUT/ERROR/STATUS until board leaves RUNNING state.
        If interrupted (SIGINT or IDE graceful-stop stdin line), ensures PKT_STOP is sent
        and verifies both final STATUS and seq-matching PKT_ACK(PKT_STOP); returns 1 on timeout/NACK,
        or EXIT_CLEANUP_WARN (3) if the master VM stopped/exited cleanly but local or remote cleanup failed."""
        self.cleanup_warnings.clear()
        done = {
            'flag': False,
            'rc': 0,
            'stop_sent': False,
            'stop_seq': None,
            'stop_ack': False,
            'stop_deadline': None,
        }

        def _get_holder_seq():
            if stop_seq_holder is None:
                return None
            lk = stop_seq_holder.get('lock')
            if lk is not None:
                with lk:
                    return stop_seq_holder.get('seq')
            return stop_seq_holder.get('seq')

        def on_status(state, slot, mem_used, mem_peak, msg):
            if state in ('IDLE', 'ERROR', 'OOM', 'SAFE') and msg in ('finished', 'stopped', 'error'):
                done['flag'] = True
                if msg == 'error':
                    done['rc'] = 1

        self.status_cb = on_status
        prev_handler = None
        interrupted = {'yes': False}

        def handle_sigint(signum, frame):
            interrupted['yes'] = True

        if stop_on_sigint:
            prev_handler = signal.signal(signal.SIGINT, handle_sigint)
        try:
            while True:
                if interrupted['yes'] or (stop_event is not None and stop_event.is_set()):
                    interrupted['yes'] = False
                    if not done['stop_sent']:
                        done['stop_sent'] = True
                        done['stop_deadline'] = time.monotonic() + stop_timeout
                        print('\n[chaino] Interrupt requested — sending STOP...', file=sys.stderr, flush=True)
                        # Coordinate with stdin watcher thread so PKT_STOP is transmitted once with a known seq
                        if stop_seq_holder is not None and stop_seq_holder.get('lock') is not None:
                            with stop_seq_holder['lock']:
                                already = stop_seq_holder.get('seq')
                                if already is None:
                                    seq = self.send(PKT_STOP)
                                    stop_seq_holder['seq'] = seq
                                else:
                                    seq = already
                        else:
                            already = stop_seq_holder.get('seq') if stop_seq_holder is not None else None
                            if already is None:
                                seq = self.send(PKT_STOP)
                                if stop_seq_holder is not None:
                                    stop_seq_holder['seq'] = seq
                            else:
                                seq = already
                        done['stop_seq'] = seq

                if not done['stop_sent']:
                    if done['flag']:
                        break
                else:
                    if done['flag'] and done['stop_ack']:
                        break
                    if done['stop_deadline'] is not None and time.monotonic() >= done['stop_deadline']:
                        missing = []
                        if not done['stop_ack']:
                            missing.append('STOP ACK')
                        if not done['flag']:
                            missing.append('최종 STATUS')
                        print(
                            f'[chaino] ERROR: 보드 정지 확인 실패 ({", ".join(missing)} 미수신, seq={done["stop_seq"]}) — '
                            f'보드 프로그램이 아직 실행 중일 수 있습니다. '
                            f'보드를 리셋하거나 [Chaino → 보드 실행 중단(STOP)]을 실행해 주세요.',
                            file=sys.stderr, flush=True,
                        )
                        done['rc'] = 1
                        break

                fr = self.recv_frame(timeout=0.1)
                if fr is None:
                    continue
                ptype, fseq, payload = fr
                if ptype == PKT_ACK and len(payload) >= 1 and payload[0] == PKT_STOP:
                    expected_seq = done['stop_seq'] if done['stop_seq'] is not None else _get_holder_seq()
                    if expected_seq is not None and fseq == expected_seq:
                        done['stop_ack'] = True
                    continue
                if ptype == PKT_NACK and len(payload) >= 1 and payload[0] == PKT_STOP:
                    expected_seq = done['stop_seq'] if done['stop_seq'] is not None else _get_holder_seq()
                    if expected_seq is not None and fseq == expected_seq:
                        reason = payload[2:].decode('utf-8', errors='replace') if len(payload) > 2 else 'rejected'
                        print(f'[chaino] ERROR: 보드가 STOP 요청을 거절했습니다 ({reason})', file=sys.stderr, flush=True)
                        done['rc'] = 1
                        break
                self._dispatch_async(ptype, payload)
        finally:
            if prev_handler is not None:
                signal.signal(signal.SIGINT, prev_handler)
        if done['rc'] == 0 and self.cleanup_warnings:
            return EXIT_CLEANUP_WARN
        return done['rc']


# ---------------- Compiler & CLI ----------------

def parse_sfc_header(sfc_bytes: bytes):
    if len(sfc_bytes) < 20 or sfc_bytes[:4] != b'\x1bSfc':
        raise RuntimeError('Compiled output is not a valid SofiaScript .sfc bytecode file')
    ver = struct.unpack('<H', sfc_bytes[4:6])[0]
    host_hash = struct.unpack('<I', sfc_bytes[8:12])[0]
    return ver, host_hash


def compile_sf(sf_path: str, hostlist_text: str, device_api=None) -> bytes:
    sf_abs = os.path.abspath(sf_path)
    root = os.path.dirname(sf_abs)
    build_dir = os.path.join(root, 'build')
    os.makedirs(build_dir, exist_ok=True)
    stem = os.path.splitext(os.path.basename(sf_abs))[0]
    sfc_path = os.path.join(build_dir, f'{stem}.sfc')
    hl_path = os.path.join(build_dir, 'chaino.hostlist')
    with open(hl_path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(hostlist_text)

    cmd = [sys.executable, '-X', 'utf8', os.path.join(HERE, 'chaino_compile.py'),
           COMPILER, '--host-list', hl_path]
    if device_api:
        cmd.extend(['--device-api', device_api])
    if os.path.isdir(DEFAULT_LIB_DIR):
        cmd.extend(['--lib-dir', DEFAULT_LIB_DIR])
    cmd.extend(['--save', sfc_path, sf_abs])
    r = subprocess.run(cmd, cwd=root, stdout=subprocess.DEVNULL)
    if r.returncode != 0:
        try:
            with open(sf_abs, 'r', encoding='utf-8', errors='replace') as sf_f:
                src_text = sf_f.read()
            import re as _re
            if _re.search(r'^\s*import\s+rp2040\b', src_text, _re.M):
                print("힌트: 'import rp2040' 모듈은 'import chaino'로 통합되었습니다. "
                      "'import chaino as ch'와 'let hana = ch.Hana()'를 사용해 주세요.",
                      file=sys.stderr, flush=True)
        except OSError:
            pass
        raise RuntimeError(f'Compilation failed (exit {r.returncode})')
    with open(sfc_path, 'rb') as f:
        return f.read()


ChainoClient = Rp2040Client


def main(argv):
    if len(argv) == 3 and argv[1] == '--build-module':
        return subprocess.call([sys.executable, '-X', 'utf8', os.path.join(HERE, 'chaino_compile.py'),
                                COMPILER, '--host-list', DEFAULT_HOSTLIST, '--lib-dir', DEFAULT_LIB_DIR,
                                '--firmware', os.path.abspath(argv[2])])
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
        sys.stderr.reconfigure(encoding='utf-8')

    port = os.environ.get('SOFIA_CHAINO_PORT') or os.environ.get('SOFIA_RP2040_PORT')
    sim = False
    board = None
    flash_path = None
    uf2_path = None
    as_json = False
    autorun = True
    monitor = True
    action = 'run'
    sf_path = None
    hostlist_out = None
    set_addr_spec = None

    i = 1
    while i < len(argv):
        a = argv[i]
        if a == '--port' and i + 1 < len(argv):
            port = argv[i + 1]; i += 2
        elif a == '--sim':
            sim = True; i += 1
        elif a == '--board' and i + 1 < len(argv):
            board = argv[i + 1]; i += 2
        elif a == '--flash' and i + 1 < len(argv):
            flash_path = argv[i + 1]; i += 2
        elif a == '--uf2' and i + 1 < len(argv):
            uf2_path = argv[i + 1]; i += 2
        elif a == '--json':
            as_json = True; i += 1
        elif a == '--no-autorun':
            autorun = False; i += 1
        elif a == '--no-monitor':
            monitor = False; i += 1
        elif a == '--status':
            action = 'status'; i += 1
        elif a == '--flash-uf2':
            action = 'flash_uf2'; i += 1
        elif a == '--scan-i2c':
            action = 'scan_i2c'; i += 1
        elif a == '--set-addr' and i + 1 < len(argv):
            action = 'set_addr'; set_addr_spec = argv[i + 1]; i += 2
        elif a == '--bootsel':
            action = 'bootsel'; i += 1
        elif a == '--info':
            action = 'info'; i += 1
        elif a == '--stop':
            action = 'stop'; i += 1
        elif a == '--erase':
            action = 'erase'; i += 1
        elif a == '--ports':
            action = 'ports'; i += 1
        elif a == '--boards':
            action = 'boards'; i += 1
        elif a == '--hostlist' and i + 1 < len(argv):
            action = 'hostlist'; hostlist_out = argv[i + 1]; i += 2
        elif not a.startswith('-') and sf_path is None:
            sf_path = a; i += 1
        else:
            print(__doc__, file=sys.stderr)
            return 2

    resolved_uf2 = uf2_path or uf2_for_board(board)

    if action == 'status':
        st = detect_rp2040_status(preferred_port=port, uf2_path=resolved_uf2)
        st['uf2_variants'] = {
            'hana': {'path': DEFAULT_UF2_HANA, 'ready': os.path.isfile(DEFAULT_UF2_HANA)},
            'pico': {'path': DEFAULT_UF2_PICO, 'ready': os.path.isfile(DEFAULT_UF2_PICO)},
        }
        if as_json:
            print(json.dumps(st, ensure_ascii=False))
        else:
            print(st['message'])
        return 0

    if action == 'flash_uf2':
        res = flash_uf2_to_rp2040(uf2_path=resolved_uf2, preferred_port=port)
        if as_json:
            print(json.dumps(res, ensure_ascii=False))
        else:
            print(res['message'], file=sys.stdout if res['ok'] else sys.stderr)
        return 0 if res['ok'] else 1

    if action == 'ports':
        ports = list_serial_ports()
        if not ports:
            print('(no serial ports detected)')
        else:
            for dev, desc in ports:
                print(f'{dev}\t{desc}')
        return 0

    if action == 'boards':
        devices = list_usb_devices()
        if as_json:
            print(json.dumps(devices, ensure_ascii=False))
        elif not devices:
            print('(no USB boards detected)')
        else:
            for d in devices:
                ps = ','.join(d.get('ports') or []) or ('HID' if d.get('has_hid') else d.get('mode', '-'))
                vp = f'{d.get("vid_hex", "")}:{d.get("pid_hex", "")}' if d.get('vid_hex') else '-'
                print(f'{ps}\t{d.get("family", "unknown")}\t{d.get("confidence", "unknown")}\t{vp}\t{d.get("label", "")}')
        return 0

    if action == 'hostlist':
        if not os.path.isfile(DEFAULT_HOSTLIST):
            print(f'chaino: hostlist.txt missing; run python {os.path.join(HERE, "build.py")}', file=sys.stderr)
            return 1
        shutil.copy2(DEFAULT_HOSTLIST, hostlist_out)
        return 0

    if action == 'set_addr':
        try:
            if ':' in set_addr_spec:
                t_s, n_s = set_addr_spec.split(':', 1)
                _t = int(t_s, 0)
                _n = int(n_s, 0)
            else:
                _t = 0
                _n = int(set_addr_spec, 0)
            if _t != 0 and not (0x08 <= _t <= 0x77):
                raise ValueError(f'Target I2C address out of range (must be 0 or 0x08..0x77, got {_t})')
            if not (0x08 <= _n <= 0x77):
                raise ValueError(f'New I2C address out of range (must be 0x08..0x77, got {_n})')
        except ValueError as e:
            print(f'chaino: {e}', file=sys.stderr)
            return 1

    transport = open_transport(port=port, sim=sim, flash_path=flash_path, board=board or 'hana')
    client = Rp2040Client(transport)
    try:
        def _verify_chaino_target():
            info = client.hello()
            h_id = info.get('host_id')
            if h_id and h_id not in ('chaino', 'rp2040'):
                raise RuntimeError(f'연결된 보드는 Chaino가 아니라 Sofia {h_id}입니다.')
            return info

        if action == 'info':
            info = _verify_chaino_target()
            if as_json:
                print(json.dumps(info, ensure_ascii=False))
            else:
                for k, v in info.items():
                    val = f'0x{v:08X}' if k in ('host_api_hash', 'fault_pc', 'fault_lr') else v
                    print(f'{k}: {val}')
            return 0

        if action == 'scan_i2c':
            info = _verify_chaino_target()
            nodes = client.chain_scan()
            total = client.last_scan_total
            truncated = client.last_scan_truncated
            trunc_msg = (
                f'총 {total}대 중 상위 {len(nodes)}대만 표시되었습니다 '
                f'(USB 스캔 최대 {len(nodes)}대 제한; 전체 목록은 코드에서 ch.scan()을 사용하세요)'
            ) if truncated else ''
            if as_json:
                print(json.dumps({
                    'ok': True,
                    'board': info,
                    'nodes': nodes,
                    'total': total,
                    'truncated': truncated,
                    'message': trunc_msg,
                }, ensure_ascii=False))
            elif not nodes:
                print('(연결된 I2C 체인 슬레이브 없음)')
            else:
                for nd in nodes:
                    print(f'{nd["addr_hex"]}\t{nd["who"]}')
                if truncated:
                    print(f'[chaino] 안내: {trunc_msg}')
            return 0

        if action == 'set_addr':
            if ':' in set_addr_spec:
                t_s, n_s = set_addr_spec.split(':', 1)
                target_addr = int(t_s, 0)
                new_addr = int(n_s, 0)
            else:
                target_addr = 0
                new_addr = int(set_addr_spec, 0)
            # BUG-05: validate BEFORE talking to the board so invalid input sends 0 packets
            if target_addr != 0 and not (0x08 <= target_addr <= 0x77):
                raise ValueError(f'Target I2C address out of range (must be 0 or 0x08..0x77, got {target_addr})')
            if not (0x08 <= new_addr <= 0x77):
                raise ValueError(f'New I2C address out of range (must be 0x08..0x77, got {new_addr})')
            _verify_chaino_target()
            saved = client.chain_set_addr(target_addr, new_addr)
            res = {
                'ok': True,
                'target_addr': target_addr,
                'new_addr': saved,
                'new_addr_hex': f'0x{saved:02X}',
                'message': f'주소 0x{saved:02X} 저장 완료 (리셋 후 적용됩니다)',
            }
            if as_json:
                print(json.dumps(res, ensure_ascii=False))
            else:
                print(res['message'])
            return 0

        if action == 'stop':
            _verify_chaino_target()
            warnings = client.stop()
            if warnings:
                print(
                    f'[chaino] 마스터 보드는 중단되었으나 장치 또는 종료 훅 정리에 실패했습니다 ({"; ".join(warnings)}). '
                    f'일부 장치의 출력이 유지될 수 있습니다.',
                    file=sys.stderr, flush=True,
                )
                return EXIT_CLEANUP_WARN
            print('[chaino] Stopped.')
            return 0

        if action == 'erase':
            _verify_chaino_target()
            warnings = client.stop()
            client.erase(-1)
            if warnings:
                print(
                    f'[chaino] Flash 슬롯은 초기화되었으나 이전 실행의 장치 또는 종료 훅 정리에 실패했습니다 '
                    f'({"; ".join(warnings)}). 일부 장치의 출력이 유지될 수 있습니다.',
                    file=sys.stderr, flush=True,
                )
                return EXIT_CLEANUP_WARN
            print('[chaino] Flash slots erased.')
            return 0

        if action == 'bootsel':
            _verify_chaino_target()
            client.bootsel()
            print('[chaino] Rebooting into BOOTSEL (RPI-RP2) mode...')
            return 0

        if sf_path is None or not os.path.isfile(sf_path):
            print(f'chaino: file not found: {sf_path}', file=sys.stderr)
            return 2

        # 1. Query board info & live hostlist
        info = _verify_chaino_target()
        if info.get('state') == 'SLAVE' or info.get('role') == 'slave':
            raise RuntimeError('보드가 SLAVE 모드입니다. M/S 스위치를 M(마스터)으로 바꾸고 리셋해 주세요.')
        hostlist = client.get_hostlist()
        hl_check = hostlist[:-1] if hostlist.endswith('\n') else hostlist
        hl_hash = zlib.crc32(hl_check.encode('utf-8')) & 0xFFFFFFFF if hl_check else 0
        if hl_hash != info['host_api_hash']:
            raise RuntimeError(f'Hostlist hash mismatch: board=0x{info["host_api_hash"]:08X}, list=0x{hl_hash:08X}')

        # 2. Compile .sf -> .sfc using the board's exact hostlist
        api = client.module_api() if 'moduleCall:func(' in hostlist else None
        sfc_bytes = compile_sf(sf_path, hostlist, api)
        sfc_ver, sfc_hash = parse_sfc_header(sfc_bytes)

        # 3. Pre-flight compatibility & size checks before touching Flash
        if sfc_ver != info['sfc_format_ver']:
            raise RuntimeError(f'.sfc format version mismatch: compiled={sfc_ver}, board={info["sfc_format_ver"]}')
        if sfc_hash != info['host_api_hash']:
            raise RuntimeError(f'.sfc host_api_hash mismatch: compiled=0x{sfc_hash:08X}, board=0x{info["host_api_hash"]:08X}')
        if len(sfc_bytes) > info['max_loadable_sfc_bytes']:
            raise RuntimeError(f'.sfc ({len(sfc_bytes)} B) exceeds board max_loadable_sfc_bytes ({info["max_loadable_sfc_bytes"]} B)')
        if len(sfc_bytes) > info['slot_max_bytes']:
            raise RuntimeError(f'.sfc ({len(sfc_bytes)} B) exceeds Flash slot size ({info["slot_max_bytes"]} B)')

        # 4. Watch stdin for IDE graceful stop signal (\u0003) without holding Python BufferedReader locks (BUG-02)
        stop_event = threading.Event()
        watcher_done = threading.Event()
        stop_state = {'monitoring': False, 'seq': None, 'lock': threading.Lock()}

        def _trigger_watcher_stop():
            with stop_state['lock']:
                if stop_state['monitoring'] and stop_state['seq'] is None:
                    try:
                        stop_state['seq'] = client.send(PKT_STOP)
                    except Exception:
                        pass
                stop_event.set()

        def _watch_stdin_stop():
            buf = bytearray()
            try:
                fd = sys.stdin.fileno()
                if os.name == 'nt':
                    import msvcrt
                    handle = msvcrt.get_osfhandle(fd)
                    k32 = ctypes.windll.kernel32
                    avail = ctypes.c_uint32(0)
                    while not watcher_done.is_set():
                        ok = k32.PeekNamedPipe(ctypes.c_void_p(handle), None, 0, None, ctypes.byref(avail), None)
                        if not ok:
                            return  # pipe closed or non-pipe handle
                        if avail.value > 0:
                            chunk = os.read(fd, min(avail.value, 64))
                            if not chunk:
                                return
                            buf.extend(chunk)
                            if b'\x03' in buf or b'STOP\n' in buf or b'STOP\r\n' in buf:
                                _trigger_watcher_stop()
                                return
                        else:
                            watcher_done.wait(0.02)
                else:
                    import select
                    while not watcher_done.is_set():
                        r, _, _ = select.select([fd], [], [], 0.02)
                        if r:
                            chunk = os.read(fd, 64)
                            if not chunk:
                                return
                            buf.extend(chunk)
                            if b'\x03' in buf or b'STOP\n' in buf or b'STOP\r\n' in buf:
                                _trigger_watcher_stop()
                                return
            except Exception:
                return

        watcher_th = None
        if monitor and sys.stdin is not None and not sys.stdin.isatty():
            watcher_th = threading.Thread(target=_watch_stdin_stop, daemon=True)
            watcher_th.start()

        try:
            # 5. STOP -> UPLOAD -> COMMIT -> RUN
            pre_cleanup_warnings = client.stop()
            if pre_cleanup_warnings:
                print(
                    f'[chaino] 경고: 이전 실행을 중단했으나 장치 또는 종료 훅 정리에 실패했습니다 '
                    f'({"; ".join(pre_cleanup_warnings)}). 새 프로그램 실행 전 장치 출력을 확인하세요.',
                    file=sys.stderr, flush=True,
                )
            try:
                slot_idx = client.upload_sfc(sfc_bytes, sfc_ver=sfc_ver, autorun=autorun, stop_event=stop_event)
            except InterruptedError:
                if client.last_upload_cleanup_warnings:
                    print(
                        f'[chaino] 업로드 중 중단되었으나 장치 또는 종료 훅 정리에 실패했습니다 '
                        f'({"; ".join(client.last_upload_cleanup_warnings)}).',
                        file=sys.stderr, flush=True,
                    )
                    return EXIT_CLEANUP_WARN
                print('[chaino] Stopped during upload.', file=sys.stderr, flush=True)
                return 0
            if client.last_upload_cleanup_warnings:
                pre_cleanup_warnings.extend(client.last_upload_cleanup_warnings)
            slot_name = 'A' if slot_idx == 0 else 'B'
            print(f'[chaino] Uploaded {len(sfc_bytes)} bytes to Flash Slot {slot_name} (fw {info["fw_version"]})',
                  file=sys.stderr, flush=True)
            if stop_event.is_set():
                w = client.stop()
                if w or pre_cleanup_warnings:
                    return EXIT_CLEANUP_WARN
                return 0
            client.run_slot(slot_idx)
            if not monitor:
                return EXIT_CLEANUP_WARN if pre_cleanup_warnings else 0
            with stop_state['lock']:
                stop_state['monitoring'] = True
                if stop_event.is_set() and stop_state['seq'] is None:
                    stop_state['seq'] = client.send(PKT_STOP)
            rc = client.monitor_until_idle(stop_event=stop_event, stop_seq_holder=stop_state)
            if rc == 0 and pre_cleanup_warnings:
                return EXIT_CLEANUP_WARN
            return rc
        finally:
            watcher_done.set()
            if watcher_th is not None:
                watcher_th.join(timeout=0.2)
    except Exception as e:
        print(f'chaino: {e}', file=sys.stderr)
        return 1
    finally:
        transport.close()


if __name__ == '__main__':
    sys.exit(main(sys.argv))

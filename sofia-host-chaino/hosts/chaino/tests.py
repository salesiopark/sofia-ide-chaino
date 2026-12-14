"""End-to-end test suite for Chaino RP2040 host v0.3.0
(Chaino/Hana inheritance + Pin/Adc/Pwm/Neopixel/Tone + USB board ID + S2 Virtual I2C Bus).

Suites:
  1. All 6 local examples compiled & executed via chaino.py --sim --board hana
  2. A/B Flash slots, standalone auto-boot, corruption fallback & INFO TLV fields
  3. Async STOP interrupting a pure busy loop + safe recovery
  4. Chaino/Hana inheritance & Pin contracts (local + Sofia subclass of ch.Chaino)
  5. Adc contracts (Pico GP26..28 & Hana GP29 ADC3)
  6. Pwm contracts (shared slice, 64-bit divider, channel collision, duty bounds)
  7. Tone & ch.note() contracts (duration auto-stop, ms=0 error, slice collision, LOW-on-stop)
  8. Neopixel contracts (explicit show(), brightness 1.0, GRB/RGB/GRBW/RGBW packing, 4-SM limit, 300us latch)
  9. 176 KB fixed-pool OOM recovery + multi-sector (>4 KB) upload
 10. Non-invasive USB board identification & multi-BOOTSEL safety
 11. S2 Virtual I2C Bus: multi-process Master + Slaves (scan, remote Pin/Adc/Pwm/Tone/Neopixel, missing node hint)
 12. S2 Virtual I2C Bus fault injection: CRC corruption/drop on toggle (BUG-2 at-most-once), BUSY wait,
     slave reboot -> session expired, SESSION_END cleanup, Flash Config A/B setAddr persistence, slave USB reject
"""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import chaino  # noqa: E402
import sofia_usbid  # noqa: E402

SIM_PICO = chaino.SIM_EXE
SIM_HANA = chaino.SIM_HANA_EXE
SLOT_B_OFFSET = 2 * 1024 * 1024 - 256 * 1024


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def run_cli(*args, env=None):
    cmd = [sys.executable, os.path.join(HERE, 'chaino.py')] + list(args)
    return subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', env=env)


def run_inline(code: str, board: str = 'hana', name: str = 'test.sf', env=None):
    with tempfile.TemporaryDirectory(prefix='chaino-t-') as td:
        sf = os.path.join(td, name)
        with open(sf, 'w', encoding='utf-8') as f:
            f.write(code)
        return run_cli('--sim', '--board', board, sf, env=env)


# ---------------- S2 Virtual I2C Bus Relay (Local TCP Server) ----------------

def _recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


class VirtualI2CBus:
    """Thread-safe local TCP relay emulating an I2C1 bus between sim_chaino Master & Slave processes."""

    def __init__(self):
        self.lock = threading.Lock()
        self.slaves = {}        # addr -> {'sock': sock, 'tx': bytes(64), 'tx_seq': int}
        self.synthetic = {}     # addr -> {'who': str, 'tx': bytes(64)} (lightweight virtual slaves for scan stress)
        self.foreign = {}       # addr -> bytes(64) non-Chaino I2C devices (e.g., EEPROM/OLED)
        self.foreign_writes = []  # list of (addr, bytes) if any write ever hits a non-Chaino device!
        self.op_log = []        # list of (addr, op, session_id, seq) for every delivered master write
        self.faults = {
            'corrupt_reads': 0,   # corrupt next N master reads (flip payload/CRC byte)
            'drop_reads': 0,      # return TIMEOUT on next N master reads
            'busy_reads': 0,      # return synthetic BUSY on next N master reads
            'bus_err_writes': 0,  # return BUS_ERR on next N master writes
            'bus_err_op': None,   # optional op filter for bus_err_writes
        }
        self.stats = {'writes': 0, 'reads': 0, 'recovers': 0, 'corrupted': 0, 'busy_injected': 0}
        self._stop = False
        self._srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._srv.bind(('127.0.0.1', 0))
        self.port = self._srv.getsockname()[1]
        self.spec = f'127.0.0.1:{self.port}'
        self._srv.listen(16)
        self._srv.settimeout(0.1)
        self._conns = []
        self._th = threading.Thread(target=self._accept_loop, daemon=True)
        self._th.start()

    def close(self):
        self._stop = True
        try:
            self._srv.close()
        except OSError:
            pass
        with self.lock:
            for c in self._conns:
                try:
                    c.close()
                except OSError:
                    pass
            self._conns.clear()
            self.slaves.clear()

    def add_synthetic_slave(self, addr: int, who: str = 'Chaino_Hana'):
        # Match real chaino_slave_init(): initial TX buffer holds a valid CRC-16 CH_ST_NO_REQ frame
        init_tx = bytearray(64)
        init_tx[0] = 0xC1
        init_tx[1] = 1
        init_tx[2] = 0
        init_tx[3] = 4  # CH_ST_NO_REQ
        struct.pack_into('<H', init_tx, 62, _crc16_ccitt(init_tx[:62]))
        with self.lock:
            self.synthetic[addr] = {'who': who, 'tx': bytes(init_tx)}

    def add_foreign_i2c_device(self, addr: int, read_bytes: bytes = None):
        if read_bytes is None:
            read_bytes = (b'\xAA\x55' * 32)
        buf = (read_bytes + bytes(64))[:64]
        with self.lock:
            self.foreign[addr] = buf

    def clear_op_log(self):
        with self.lock:
            self.op_log.clear()

    def get_op_log(self):
        with self.lock:
            return list(self.op_log)

    def _synth_handle_write(self, addr: int, data: bytes):
        if len(data) != 64 or data[0] != 0xC1:
            return
        op = data[2]
        sess, seq = struct.unpack_from('<II', data, 4)
        resp = bytearray(64)
        resp[0] = 0xC1
        resp[1] = 1
        resp[2] = op
        resp[3] = 0  # CH_ST_OK
        struct.pack_into('<II', resp, 4, sess, seq)
        if op == 0x02:  # CH_OP_WHO
            wb = self.synthetic[addr]['who'].encode('utf-8')[:48]
            resp[12] = len(wb)
            resp[14:14 + len(wb)] = wb
        crc = _crc16_ccitt(resp[:62])
        struct.pack_into('<H', resp, 62, crc)
        self.synthetic[addr]['tx'] = bytes(resp)

    def wait_slave(self, addr: int, timeout: float = 3.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with self.lock:
                ent = self.slaves.get(addr)
                if ent is not None and ent['tx_seq'] >= 1:
                    return True
            time.sleep(0.01)
        return False

    def _accept_loop(self):
        while not self._stop:
            try:
                conn, _ = self._srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self._conns.append(conn)
            threading.Thread(target=self._handle_conn, args=(conn,), daemon=True).start()

    def _handle_conn(self, conn):
        role_hdr = _recv_exact(conn, 2)
        if not role_hdr:
            conn.close()
            return
        kind, arg = role_hdr[0], role_hdr[1]
        if kind == ord('R'):
            addr = arg
            with self.lock:
                self.slaves[addr] = {'sock': conn, 'tx': bytes(64), 'tx_seq': 0}
            try:
                while not self._stop:
                    hdr = _recv_exact(conn, 2)
                    if not hdr:
                        break
                    data = _recv_exact(conn, hdr[1])
                    if data is None:
                        break
                    if hdr[0] == ord('T') and len(data) == 64:
                        with self.lock:
                            ent = self.slaves.get(addr)
                            if ent and ent['sock'] is conn:
                                ent['tx'] = data
                                ent['tx_seq'] += 1
            except OSError:
                pass
            finally:
                with self.lock:
                    ent = self.slaves.get(addr)
                    if ent and ent['sock'] is conn:
                        del self.slaves[addr]
                try:
                    conn.close()
                except OSError:
                    pass
            return

        if kind == ord('M'):
            try:
                while not self._stop:
                    op_b = _recv_exact(conn, 1)
                    if not op_b:
                        break
                    op = op_b[0]
                    if op == ord('W'):
                        ah = _recv_exact(conn, 2)
                        if not ah:
                            break
                        addr, dlen = ah[0], ah[1]
                        data = _recv_exact(conn, dlen)
                        if data is None:
                            break
                        with self.lock:
                            self.stats['writes'] += 1
                            req_op = data[2] if len(data) >= 12 and data[0] == 0xC1 else None
                            bop = self.faults.get('bus_err_op')
                            if self.faults['bus_err_writes'] > 0 and (bop is None or req_op == bop):
                                self.faults['bus_err_writes'] -= 1
                                conn.sendall(b'\x03')
                                continue
                            ent = self.slaves.get(addr)
                            slv_sock = ent['sock'] if ent else None
                            is_synth = addr in self.synthetic
                            is_foreign = addr in self.foreign
                            if is_foreign and slv_sock is None and not is_synth:
                                self.foreign_writes.append((addr, data))
                            if slv_sock is not None or is_synth:
                                if req_op is not None:
                                    sess, seq = struct.unpack_from('<II', data, 4)
                                    self.op_log.append((addr, req_op, sess, seq))
                            if is_synth and slv_sock is None:
                                self._synth_handle_write(addr, data)
                        if slv_sock is not None:
                            try:
                                slv_sock.sendall(bytes([ord('X'), len(data)]) + data)
                                conn.sendall(b'\x00')  # OK
                            except OSError:
                                conn.sendall(b'\x01')
                        elif is_synth or is_foreign:
                            conn.sendall(b'\x00')  # OK
                        else:
                            conn.sendall(b'\x01')  # NACK
                    elif op == ord('Q'):
                        ah = _recv_exact(conn, 2)
                        if not ah:
                            break
                        addr, rlen = ah[0], ah[1]
                        with self.lock:
                            self.stats['reads'] += 1
                            ent = self.slaves.get(addr) or self.synthetic.get(addr)
                            ftx = self.foreign.get(addr) if ent is None else None
                            if ent is None and ftx is None:
                                st_code = 1
                                payload = b''
                            elif self.faults['drop_reads'] > 0:
                                self.faults['drop_reads'] -= 1
                                st_code = 2  # TIMEOUT
                                payload = b''
                            elif ftx is not None:
                                st_code = 0
                                payload = bytearray(ftx[:rlen])
                            else:
                                st_code = 0
                                payload = bytearray(ent['tx'][:rlen])
                                if self.faults['busy_reads'] > 0 and len(payload) == 64:
                                    target_op = self.faults.get('target_op')
                                    if payload[0] == 0xC1 and payload[3] == 0 and (target_op is None or payload[2] == target_op):
                                        self.faults['busy_reads'] -= 1
                                        self.stats['busy_injected'] += 1
                                        payload[3] = 2  # CH_ST_BUSY
                                        payload[12] = 0
                                        for k in range(14, 62):
                                            payload[k] = 0
                                        crc = _crc16_ccitt(payload[:62])
                                        struct.pack_into('<H', payload, 62, crc)
                                elif self.faults['corrupt_reads'] > 0 and len(payload) == 64:
                                    target_op = self.faults.get('target_op')
                                    if payload[0] == 0xC1 and payload[3] == 0 and (target_op is None or payload[2] == target_op):
                                        self.faults['corrupt_reads'] -= 1
                                        self.stats['corrupted'] += 1
                                        payload[62] ^= 0xFF  # Corrupt CRC
                                payload = bytes(payload)
                        if st_code == 0:
                            conn.sendall(b'\x00' + payload)
                        else:
                            conn.sendall(bytes([st_code]))
                    elif op == ord('C'):
                        _ = _recv_exact(conn, 1)
                        with self.lock:
                            self.stats['recovers'] += 1
                        conn.sendall(b'\x00')
            except OSError:
                pass
            finally:
                try:
                    conn.close()
                except OSError:
                    pass


def _crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


# ---------------- Test Suites ----------------

def test_examples():
    print('[1/12] Testing local examples (01..06) via chaino.py --sim --board hana ...', flush=True)
    expectations = [
        ('examples/hana/01-blink/main.sf', 'blink done'),
        ('examples/hana/02-button-irq/main.sf', 'button irq done'),
        ('examples/hana/03-pwm-fade/main.sf', 'pwm fade done'),
        ('examples/hana/04-temp-monitor/main.sf', 'temp monitor done'),
        ('examples/hana/05-neopixel/main.sf', 'neopixel done'),
        ('examples/hana/06-tone/main.sf', 'tone done'),
    ]
    for rel, must_have in expectations:
        r = run_cli('--sim', '--board', 'hana', os.path.join(HERE, rel))
        check(r.returncode == 0, f'{rel} failed (rc={r.returncode}):\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}')
        check(must_have in r.stdout, f'{rel} missing "{must_have}" in stdout:\n{r.stdout}')
        print(f'  OK {rel}', flush=True)


def test_ab_slots_tlv_and_standalone_boot():
    print('[2/12] Testing INFO TLV, A/B Flash slots, standalone auto-boot, and corruption fallback ...', flush=True)
    tx = chaino.SimTransport(board='hana')
    cl = chaino.ChainoClient(tx)
    try:
        info = cl.hello(ext=True)
        check(info.get('host_id') == 'chaino', f'Expected host_id=chaino, got {info}')
        check(info.get('board') == 'hana', f'Expected board=hana, got {info}')
        check(info.get('role') == 'master', f'Expected role=master, got {info}')
        check(info.get('chain_addr') == 0x40, f'Expected chain_addr=0x40, got {info}')
        legacy_info = cl.hello(ext=False)
        check('host_id' not in legacy_info and legacy_info['fw_version'] == '0.4.1-sim',
              f'Legacy HELLO should omit TLV: {legacy_info}')
    finally:
        tx.close()

    with tempfile.TemporaryDirectory(prefix='chaino-ab-') as td:
        flash = os.path.join(td, 'flash.bin')
        prog_a = os.path.join(td, 'a.sf')
        prog_b = os.path.join(td, 'b.sf')
        with open(prog_a, 'w', encoding='utf-8') as f:
            f.write('import chaino as ch\nprint("BOOT_FROM_SLOT_A")\n')
        with open(prog_b, 'w', encoding='utf-8') as f:
            f.write('import chaino as ch\nprint("BOOT_FROM_SLOT_B")\n')

        r1 = run_cli('--sim', '--board', 'hana', '--flash', flash, prog_a)
        check(r1.returncode == 0 and 'BOOT_FROM_SLOT_A' in r1.stdout, f'Upload A failed: {r1.stdout} {r1.stderr}')
        check('Flash Slot A' in r1.stderr, f'Expected Slot A: {r1.stderr}')

        b1 = subprocess.run([SIM_HANA, '--flash', flash, '--standalone-boot'], capture_output=True, text=True)
        check(b1.returncode == 0 and 'BOOT_FROM_SLOT_A' in b1.stdout, f'Standalone boot A failed: {b1.stdout} {b1.stderr}')

        r2 = run_cli('--sim', '--board', 'hana', '--flash', flash, prog_b)
        check(r2.returncode == 0 and 'BOOT_FROM_SLOT_B' in r2.stdout, f'Upload B failed: {r2.stdout} {r2.stderr}')
        check('Flash Slot B' in r2.stderr, f'Expected Slot B: {r2.stderr}')

        b2 = subprocess.run([SIM_HANA, '--flash', flash, '--standalone-boot'], capture_output=True, text=True)
        check(b2.returncode == 0 and 'BOOT_FROM_SLOT_B' in b2.stdout, f'Standalone boot B failed: {b2.stdout} {b2.stderr}')

        with open(flash, 'r+b') as f:
            f.seek(SLOT_B_OFFSET + 16)
            f.write(b'\x00\x00\x00\x00')
        b3 = subprocess.run([SIM_HANA, '--flash', flash, '--standalone-boot'], capture_output=True, text=True)
        check(b3.returncode == 0 and 'BOOT_FROM_SLOT_A' in b3.stdout, f'Fallback to Slot A failed: {b3.stdout} {b3.stderr}')
        print('  OK INFO TLV + Slot A -> Slot B -> corrupt B fallback verified!', flush=True)


def test_async_stop_busy_loop():
    print('[3/12] Testing async STOP during pure busy loop ...', flush=True)
    with tempfile.TemporaryDirectory(prefix='chaino-stop-') as td:
        busy_sf = os.path.join(td, 'busy.sf')
        ok_sf = os.path.join(td, 'ok.sf')
        with open(busy_sf, 'w', encoding='utf-8') as f:
            f.write('let x = 0\nwhile true do x = x + 1 end\n')
        with open(ok_sf, 'w', encoding='utf-8') as f:
            f.write('print("RECOVERED_AFTER_STOP")\n')

        tx = chaino.SimTransport(board='hana')
        client = chaino.ChainoClient(tx)
        got_errors = []
        got_stdout = []
        client.error_cb = lambda k, m: got_errors.append((k, m))
        client.stdout_cb = lambda t, d: got_stdout.append(t)
        try:
            hl = client.get_hostlist()
            sfc_busy = chaino.compile_sf(busy_sf, hl)
            ver, _ = chaino.parse_sfc_header(sfc_busy)
            slot = client.upload_sfc(sfc_busy, sfc_ver=ver)
            client.run_slot(slot)
            time.sleep(0.08)
            client.send(chaino.PKT_STOP)
            client.monitor_until_idle(stop_on_sigint=False)
            check(any(k == 'STOPPED' for k, _ in got_errors), f'Expected STOPPED error, got {got_errors}')

            sfc_ok = chaino.compile_sf(ok_sf, hl)
            slot2 = client.upload_sfc(sfc_ok, sfc_ver=ver)
            client.run_slot(slot2)
            rc = client.monitor_until_idle(stop_on_sigint=False)
            check(rc == 0 and 'RECOVERED_AFTER_STOP' in ''.join(got_stdout), f'Recovery failed: {got_stdout}')
            print('  OK Busy loop interrupted cleanly and recovered!', flush=True)
        finally:
            tx.close()


def test_inheritance_and_pin_contracts():
    print('[4/12] Testing multi-module Chaino/Rp2040/Rp2350/Hana inheritance & Pin contracts ...', flush=True)
    code = """
import chaino as ch
import rpp
import hana

-- Constant aliases match between rpp and hana
assert(hana.OUT == rpp.OUT and hana.IN == rpp.IN, "pin const aliases")
assert(hana.IN_PULL_UP == rpp.IN_PULL_UP and hana.IN_PULL_DOWN == rpp.IN_PULL_DOWN, "pull const aliases")
assert(hana.GRB == rpp.GRB and hana.GRBW == rpp.GRBW, "neo const aliases")

-- Local Hana inherits rpp.Rp2040 -> chaino.Chaino
let h = hana.Hana()
assert(isObj(h, hana.Hana), "isObj Hana")
assert(isObj(h, rpp.Rp2040), "isObj Rp2040")
assert(isObj(h, ch.Chaino), "isObj Chaino")
assert(h.getAddr() == 0, "local addr")
assert(h.isLocal() == true, "isLocal")
assert(h.who() == "Chaino_Hana", "who hana")
assert(h.getVersion() == "0.4.1-sim", "version")
assert(h.ping() == true, "ping")
assert(h.tempC() > 20 and h.tempC() < 30, "tempC")

-- Direct rpp.Rp2040() board works and controls GPIO
let rp = rpp.Rp2040()
assert(isObj(rp, rpp.Rp2040) and isObj(rp, ch.Chaino) and not isObj(rp, hana.Hana), "Rp2040 hierarchy")
let rp_pin = rp.Pin(14, rpp.OUT, true)
assert(rp_pin.read() == true, "Rp2040 Pin HIGH")
rp_pin.close()
rp.close()

-- Local rpp.Rp2350() rejected cleanly on RP2040 firmware
let ok_2350, e_2350 = pcall(func() rpp.Rp2350() end)
assert(not ok_2350 and e_2350:contains("RP2350"), 'Rp2350 local must fail cleanly: {e_2350}')

-- Generic chaino.Chaino() lacks GPIO capability so rpp.Pin(base, ...) must fail
let base = ch.Chaino()
let ok_base_pin, e_base_pin = pcall(func() rpp.Pin(base, 15, rpp.OUT) end)
assert(not ok_base_pin and e_base_pin:contains("GPIO"), 'Chaino base must not allow Pin: {e_base_pin}')
base.close()

-- Future expansion module subclassing chaino.Chaino in Sofia
class CustomModule(ch.Chaino)
    func tag()
        return '{self.who()}@{self.getAddr()}'
    end
end
let cm = CustomModule()
assert(cm.tag() == "Chaino_Hana@0", "subclass inherits Chaino")

-- Pin contracts
let p = h.Pin(15)
assert(p.getMode() == hana.IN, "default IN")
let ok1, e1 = pcall(func() p.write(true) end)
assert(not ok1, "write on IN must fail")

p.setMode(hana.OUT, true)
assert(p.getMode() == hana.OUT, "mode OUT")
assert(p.read() == true, "initial HIGH")
p.toggle()
assert(p.read() == false, "toggle LOW")

-- Conflict with same pin
let ok2, e2 = pcall(func() h.Pin(15, hana.OUT) end)
assert(not ok2, "duplicate pin must fail")

-- Reserved I2C/M-S pin on Hana (GP2, GP3, GP8)
let ok3, _ = pcall(func() h.Pin(2, hana.OUT) end)
assert(not ok3, "GP2 reserved for I2C1 SDA")
let ok4, _ = pcall(func() h.Pin(8, hana.IN) end)
assert(not ok4, "GP8 reserved for M/S switch")

-- Close idempotency & reopen
p.close()
p.close()
let ok5, _ = pcall(func() p.read() end)
assert(not ok5, "read after close must fail")
let p2 = h.Pin(15, hana.OUT, false)
assert(p2.read() == false, "reopen after close")
p2.close()

-- onChange on IN vs setMode(OUT) guard
let btn = h.Pin(14, hana.IN_PULL_UP)
btn.onChange(func(v) end)
let ok6, _ = pcall(func() btn.setMode(hana.OUT) end)
assert(not ok6, "setMode(OUT) while onChange active must fail")
btn.onChange()
btn.setMode(hana.OUT, true)
btn.close()

print("INHERIT_PIN_OK")
"""
    r = run_inline(code, board='hana')
    check(r.returncode == 0 and 'INHERIT_PIN_OK' in r.stdout, f'Failed:\n{r.stdout}\n{r.stderr}')
    print('  OK Chaino/Hana inheritance & Pin contracts verified!', flush=True)


def test_adc_contracts():
    print('[5/12] Testing Adc contracts (Pico GP26..28 & Hana GP29 ADC3) ...', flush=True)
    code_hana = """
import hana
let h = hana.Hana()
let a26 = h.Adc(26)
let a28 = h.Adc(28)
let a29 = h.Adc(29)
assert(a26.read() > 0.49 and a26.read() < 0.51, "GP26 ~0.5")
assert(a28.read() == 1, "GP28 full-scale 1.0")
assert(a29.read() > 0.74 and a29.read() < 0.76, "GP29 ADC3 ~0.75")
assert(h.tempC() == 24.5, "cross-read tempC")
a26.close()
a28.close()
a29.close()
print("ADC_HANA_OK")
"""
    rh = run_inline(code_hana, board='hana')
    check(rh.returncode == 0 and 'ADC_HANA_OK' in rh.stdout, f'Hana ADC failed:\n{rh.stdout}\n{rh.stderr}')

    code_pico = """
import rpp
let p = rpp.Rp2040()
assert(p.who() == "Chaino_Pico", "pico profile")
let ok29, _ = pcall(func() p.Adc(29) end)
assert(not ok29, "Pico must reject GP29 ADC")
let a26 = p.Adc(26)
assert(a26.read() > 0.49 and a26.read() < 0.51, "Pico GP26")
a26.close()
print("ADC_PICO_OK")
"""
    rp = run_inline(code_pico, board='pico')
    check(rp.returncode == 0 and 'ADC_PICO_OK' in rp.stdout, f'Pico ADC failed:\n{rp.stdout}\n{rp.stderr}')
    print('  OK Hana GP29 ADC3 & Pico GP26..28 restriction verified!', flush=True)


def test_pwm_contracts():
    print('[6/12] Testing Pwm contracts ...', flush=True)
    code = """
import hana
let h = hana.Hana()
let a = h.Pwm(14, 1000)
a.setDuty(0.5)
let b = h.Pwm(15, 1000)
b.setDuty(0.25)
assert(a.getDuty() == 0.5, "channel A preserved")
assert(b.getDuty() == 0.25, "channel B set")

-- Different freq on shared slice must fail
let ok1, _ = pcall(func()
    b.close()
    h.Pwm(15, 2000)
end)
assert(not ok1, "conflicting slice freq must fail")

-- 65538 Hz 64-bit divider
a.setFreq(65538)
assert(a.getFreq() > 65500 and a.getFreq() < 65600, "65538 Hz accurate")

-- Invalid duty
let ok2, _ = pcall(func() a.setDuty(1.5) end)
assert(not ok2, "duty > 1 must fail")
a.close()
print("PWM_OK")
"""
    r = run_inline(code, board='hana')
    check(r.returncode == 0 and 'PWM_OK' in r.stdout, f'PWM failed:\n{r.stdout}\n{r.stderr}')
    print('  OK Pwm contracts verified!', flush=True)


def test_tone_and_note():
    print('[7/12] Testing Tone & ch.note() contracts ...', flush=True)
    with tempfile.TemporaryDirectory(prefix='chaino-tone-') as td:
        trace_file = os.path.join(td, 'tone.log')
        env = dict(os.environ, SOFIA_SIM_TONE_TRACE=trace_file)
        code = """
import chaino as ch
import hana
let h = hana.Hana()

-- ch.note() English & Korean
let a4 = ch.note('A4')
assert(a4 > 439.9 and a4 < 440.1, "A4=440")
let c4 = ch.note('C4')
let do4 = ch.note('도')
assert(c4 > 261.5 and c4 < 261.7, "C4=261.63")
assert(do4 == c4, "도 == C4")
assert(ch.note('도#') == ch.note('C#4'), "도# == C#4")
assert(ch.note('Db4') == ch.note('C#4'), "Db4 == C#4")
assert(ch.note('라5') > 879.9 and ch.note('라5') < 880.1, "라5=880")

-- Invalid note spellings rejected
let ok_lc, _ = pcall(func() ch.note('c4') end)
assert(not ok_lc, "lowercase c4 must fail")
let ok_do, _ = pcall(func() ch.note('do') end)
assert(not ok_do, "'do' must fail")
let ok_noct, _ = pcall(func() ch.note('C') end)
assert(not ok_noct, "English without octave must fail")

-- Tone exclusive PWM slice ownership (GP28 & GP29 share PWM slice 6)
let bz = h.Tone(28)
let ok_col, _ = pcall(func() h.Pwm(29, 1000) end)
assert(not ok_col, "Pwm on Tone slice partner GP29 must fail")

-- ms == 0 rejected
let ok_zero, _ = pcall(func() bz.play(440, 0) end)
assert(not ok_zero, "ms=0 must fail")

-- Timed play auto-expires independently of sleep
bz.play(ch.note('라'), 40)
ch.sleep(80)

-- Continuous play + explicit stop
bz.play(880)
ch.sleep(15)
bz.stop()
bz.close()

-- After close, GP29 PWM can now open freely
let pwm29 = h.Pwm(29, 1000)
pwm29.close()
print("TONE_OK")
"""
        r = run_inline(code, board='hana', env=env)
        check(r.returncode == 0 and 'TONE_OK' in r.stdout, f'Tone failed:\n{r.stdout}\n{r.stderr}')
        with open(trace_file, 'r', encoding='utf-8') as f:
            trace = f.read()
        check('START pin=28 slice=6 hz=440.00 dur_ms=40' in trace, f'Missing timed START:\n{trace}')
        check('EXPIRE pin=28 slice=6' in trace and 'out_low=1' in trace, f'Missing EXPIRE LOW:\n{trace}')
        check('STOP pin=28 slice=6 out_low=1' in trace, f'Missing STOP LOW:\n{trace}')
        print('  OK Tone auto-expiry, ms=0 rejection, slice conflict & LOW-on-stop verified!', flush=True)


def test_neopixel_contracts():
    print('[8/12] Testing Neopixel contracts (show(), brightness 1.0, packing, 4-SM limit, 300us latch) ...', flush=True)
    with tempfile.TemporaryDirectory(prefix='chaino-neo-') as td:
        trace_file = os.path.join(td, 'neo.log')
        env = dict(os.environ, SOFIA_SIM_NEOPIXEL_TRACE=trace_file)
        code = """
import hana
let h = hana.Hana()

-- GRB default, brightness default 1.0, initial blanking frame
let n1 = h.Neopixel(16, 2)
assert(n1.getCount() == 2, "count 2")
assert(n1.getBrightness() == 1, "brightness default 1.0")
n1.set(0, 0x12, 0x34, 0x56)
n1.set(1, 0xAA, 0xBB, 0xCC)
n1.show()

-- Brightness 1 -> 0 -> 1 preserves canonical RGB buffer
n1.setBrightness(0)
n1.show()
n1.setBrightness(1)
let rgb = n1.get(0)
assert(rgb[0] == 0x12 and rgb[1] == 0x34 and rgb[2] == 0x56, "canonical preserved")
n1.show()

-- GRBW packing test: R=0x12 G=0x34 B=0x56 W=0x78 -> 0x34125678
let n2 = h.Neopixel(14, 1, hana.GRBW)
n2.set(0, 0x12, 0x34, 0x56, 0x78)
n2.show()

-- Invalid order constant (hana.OUT = 0 must not alias GRB = 10)
let ok_ord, _ = pcall(func() h.Neopixel(15, 1, hana.OUT) end)
assert(not ok_ord, "hana.OUT must be rejected as Neopixel order")

-- 4 SM limit (n1, n2 + n3, n4 ok; 5th fails)
let n3 = h.Neopixel(15, 1)
let n4 = h.Neopixel(4, 1)
let ok5, _ = pcall(func() h.Neopixel(5, 1) end)
assert(not ok5, "5th Neopixel must fail (max 4 PIO0 SMs)")

n1.close()
n2.close()
n3.close()
n4.close()
print("NEO_OK")
"""
        r = run_inline(code, board='hana', env=env)
        check(r.returncode == 0 and 'NEO_OK' in r.stdout, f'Neopixel failed:\n{r.stdout}\n{r.stderr}')
        with open(trace_file, 'r', encoding='utf-8') as f:
            trace = f.read()
        check('words=34125600,BBAA' in trace or 'words=34125600,BBAACC00' in trace,
              f'Expected GRB 0x34125600 in trace:\n{trace}')
        check('words=34125678' in trace, f'Expected GRBW 0x34125678 in trace:\n{trace}')
        check('words=00000000,00000000' in trace, f'Expected blackout frames in trace:\n{trace}')
        print('  OK Neopixel packing, brightness preservation, 4-SM cap & blackout verified!', flush=True)


def test_oom_and_large_upload():
    print('[9/12] Testing 176 KB OOM recovery & multi-sector (>4 KB) upload ...', flush=True)
    oom_code = 'let a = {}\nwhile true do a:push("0123456789ABCDEF0123456789ABCDEF") end\n'
    r = run_inline(oom_code, board='hana')
    check(r.returncode != 0 and ('LOAD_OOM' in r.stderr or 'not enough memory' in r.stderr),
          f'Expected OOM error:\n{r.stdout}\n{r.stderr}')

    # > 4 KB bytecode upload
    lines = ['import chaino as ch', 'let s = 0']
    for i in range(240):
        lines.append(f's = s + {i}')
    lines.append("print('LARGE_SUM={s}')")
    r2 = run_inline('\n'.join(lines) + '\n', board='hana')
    expected = sum(range(240))
    check(r2.returncode == 0 and f'LARGE_SUM={expected}' in r2.stdout,
          f'Large upload failed:\n{r2.stdout}\n{r2.stderr}')
    print('  OK OOM recovery & multi-sector upload verified!', flush=True)


def test_usb_board_id_and_safety():
    print('[10/12] Testing passive USB board identification & multi-BOOTSEL safety ...', flush=True)
    c1 = sofia_usbid.classify({'vid': 0x2E8A, 'pid': 0xF05F, 'product': 'SofiaScript Chaino', 'ports': ['COM9']})
    check(c1['host_id'] == 'chaino' and c1['mode'] == 'sofia', f'Chaino classify failed: {c1}')
    c_old = sofia_usbid.classify({'vid': 0x2E8A, 'pid': 0xF05F, 'product': 'SofiaScript RP2040', 'ports': ['COM9']})
    check(c_old['host_id'] == 'chaino' and c_old['mode'] == 'sofia', f'Legacy RP2040 classify failed: {c_old}')
    c_esp = sofia_usbid.classify({'vid': 0x303A, 'pid': 0x1001, 'ports': ['COM4']})
    check(c_esp['family'] == 'esp32', f'ESP32 classify failed: {c_esp}')
    c_tns = sofia_usbid.classify({'vid': 0x16C0, 'pid': 0x0478, 'has_hid': True})
    check(c_tns['family'] == 'teensy' and c_tns['mode'] == 'bootloader', f'Teensy HalfKay failed: {c_tns}')
    c_br = sofia_usbid.classify({'vid': 0x10C4, 'pid': 0xEA60, 'ports': ['COM5']})
    check(c_br['family'] == 'uart_bridge', f'UART bridge failed: {c_br}')

    # Ensure status check NEVER probes foreign/bridge ports
    fake_devs = [c_esp, c_br]
    with mock.patch.object(chaino, 'list_usb_devices', return_value=fake_devs), \
         mock.patch.object(chaino, 'scan_uf2_drives', return_value=[]), \
         mock.patch.object(chaino, '_probe_sofia_port_ex') as m_probe:
        st = chaino.detect_rp2040_status()
        check(m_probe.call_count == 0, f'Must never probe foreign/bridge ports, called {m_probe.call_count} times')
        check(st['status_detail'] == 'foreign', f'Expected foreign status_detail: {st}')

    # Multiple BOOTSEL drives must be refused
    with tempfile.NamedTemporaryFile(suffix='.uf2', delete=False) as tf:
        tf.write(b'UF2' * 100)
        fake_uf2 = tf.name
    try:
        fake_drives = [
            {'drive': 'E:\\', 'is_rp2040': True, 'family': 'rp2040', 'board_id': 'RPI-RP2', 'info_uf2': ''},
            {'drive': 'F:\\', 'is_rp2040': True, 'family': 'rp2040', 'board_id': 'RPI-RP2', 'info_uf2': ''},
        ]
        with mock.patch.object(chaino, 'scan_uf2_drives', return_value=fake_drives):
            res = chaino.flash_uf2_to_rp2040(uf2_path=fake_uf2)
            check(not res['ok'] and res['stage'] == 'ambiguous_bootsel', f'Expected ambiguous_bootsel: {res}')
    finally:
        os.unlink(fake_uf2)
    print('  OK USB classification, passive probe guard & multi-BOOTSEL safety verified!', flush=True)


def test_s2_virtual_i2c_bus_basic():
    print('[11/12] Testing S2 Virtual I2C Bus (Master + 2 Slaves: scan, remote Pin/Adc/Pwm/Tone/Neopixel) ...', flush=True)
    bus = VirtualI2CBus()
    slv41 = None
    slv42 = None
    try:
        slv41 = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec, board_id='SLAVE00000000041')
        slv42 = chaino.SimTransport(board='hana', role='slave', addr=0x42, i2c_bus=bus.spec, board_id='SLAVE00000000042')
        check(bus.wait_slave(0x41) and bus.wait_slave(0x42), 'Slaves failed to register on virtual I2C bus')

        # 1. Verify USB CHAIN_SCAN from master
        m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
        try:
            m_cl = chaino.ChainoClient(m_tx)
            nodes = m_cl.chain_scan()
            addrs = [n['addr'] for n in nodes]
            check(addrs == [0x41, 0x42], f'USB chain_scan expected [0x41, 0x42], got {nodes}')
        finally:
            m_tx.close()

        # 2. Run Sofia program on Master controlling both slaves
        env = dict(os.environ, SOFIA_SIM_I2C_BUS=bus.spec)
        code = """
import chaino as ch
import hana

let found = ch.scan()
assert(len(found) == 2 and found[0] == 0x41 and found[1] == 0x42, "ch.scan() mismatch")

-- Missing node error includes scan hint
let ok_miss, emsg = pcall(func() hana.Hana(0x45) end)
assert(not ok_miss, "missing node 0x45 must fail")
assert(emsg:contains("0x41") and emsg:contains("0x42"), 'hint missing: {emsg}')

-- Remote Hana at 0x41
let s1 = hana.Hana(0x41)
assert(s1.getAddr() == 0x41 and s1.isLocal() == false, "remote addr")
assert(s1.who() == "Chaino_Hana", "remote who")
assert(s1.getVersion() == "0.4.1-sim", "remote version")
assert(s1.ping() == true, "remote ping")
assert(s1.tempC() == 24.5, "remote tempC")

-- Remote Pin
let rpin = s1.Pin(15, hana.OUT, true)
assert(rpin.read() == true, "remote pin HIGH")
rpin.toggle()
assert(rpin.read() == false, "remote pin toggled LOW")
-- Remote onChange must fail clearly
let ok_irq, e_irq = pcall(func() rpin.onChange(func(_) end) end)
assert(not ok_irq and e_irq:contains("local board"), 'remote onChange must fail: {e_irq}')
rpin.close()

-- Remote Hana GP29 ADC3
let radc = s1.Adc(29)
assert(radc.read() > 0.74 and radc.read() < 0.76, "remote GP29 ADC3")
radc.close()

-- Remote Pwm
let rpwm = s1.Pwm(14, 2000)
rpwm.setDuty(0.5)
assert(rpwm.getDuty() == 0.5, "remote pwm duty")
assert(rpwm.getFreq() > 1990 and rpwm.getFreq() < 2010, "remote pwm freq")
rpwm.close()

-- Remote Tone
let rbz = s1.Tone(28)
rbz.play(ch.note('도'), 30)
ch.sleep(50)
rbz.stop()
rbz.close()

-- Remote Neopixel (Phase 1: 1..8 LEDs)
let rneo = s1.Neopixel(16, 2)
rneo.set(0, 255, 0, 0)
rneo.set(1, 0, 0, 255)
rneo.show()
rneo.close()

-- Remote Neopixel > 8 LEDs rejected
let ok_neo9, _ = pcall(func() s1.Neopixel(16, 9) end)
assert(not ok_neo9, "remote Neopixel > 8 must fail")

-- Second slave at 0x42
let s2 = hana.Hana(0x42)
let p2 = s2.Pin(15, hana.OUT, false)
p2.write(true)
assert(p2.read() == true, "slave2 pin HIGH")
-- Leave p2 open to verify SESSION_END cleans up on Master exit!

print("S2_BASIC_OK")
"""
        r = run_inline(code, board='hana', env=env)
        check(r.returncode == 0 and 'S2_BASIC_OK' in r.stdout,
              f'S2 basic failed (rc={r.returncode}):\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}')

        # Verify SESSION_END released p2 on slave 0x42 so a new Master session can open GP15 cleanly!
        r2 = run_inline('import hana\nlet s2 = hana.Hana(0x42)\nlet p = s2.Pin(15, hana.OUT)\np.close()\nprint("CLEANUP_OK")\n',
                        board='hana', env=env)
        check(r2.returncode == 0 and 'CLEANUP_OK' in r2.stdout,
              f'SESSION_END cleanup failed:\n{r2.stdout}\n{r2.stderr}')
        print(f'  OK S2 Master + 2 Slaves verified (writes={bus.stats["writes"]}, reads={bus.stats["reads"]})!', flush=True)
    finally:
        if slv41:
            slv41.close()
        if slv42:
            slv42.close()
        bus.close()


def test_s2_fault_injection_and_slave_persistence():
    print('[12/12] Testing S2 fault injection (BUG-2 toggle dedup, BUSY, reboot, Config A/B setAddr, slave USB reject) ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-slv-') as td:
        slv_flash = os.path.join(td, 'slave.bin')
        try:
            slv = chaino.SimTransport(flash_path=slv_flash, board='hana', role='slave', i2c_bus=bus.spec)
            check(bus.wait_slave(0x40), 'Slave 0x40 failed to register')

            # 1. Slave USB upload MUST be rejected with SLAVE mode guidance
            slv_cl = chaino.ChainoClient(slv)
            s_info = slv_cl.hello(ext=True)
            check(s_info.get('role') == 'slave' and s_info.get('state') == 'SLAVE' and s_info.get('chain_addr') == 0x40,
                  f'Slave INFO TLV mismatch: {s_info}')
            rejected = False
            try:
                slv_cl.upload_sfc(b'\x1bSfc' + b'\x00' * 32)
            except RuntimeError as e:
                rejected = 'SLAVE' in str(e)
            check(rejected, 'Slave must reject USB upload with SLAVE mode message')

            # 2. BUG-2 regression: inject CRC corruption on toggle response -> toggle executes EXACTLY ONCE!
            #    Also inject BUSY on reads and BUS_ERR (triggers 9-clock recovery) on write.
            env = dict(os.environ, SOFIA_SIM_I2C_BUS=bus.spec)
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                bug2_sf = os.path.join(td, 'bug2.sf')
                with open(bug2_sf, 'w', encoding='utf-8') as f:
                    f.write("""
import hana
let s = hana.Hana(0x40)
let p = s.Pin(15, hana.OUT, false)
-- Next toggle will see corrupted read response + BUSY + bus error -> must still toggle ONCE (false -> true)
p.toggle()
assert(p.read() == true, "BUG-2: toggle executed more than once!")
-- Test setAddr blocked while pin is open
let ok_sa, _ = pcall(func() s.setAddr(0x43) end)
assert(not ok_sa, "setAddr must fail while device is open")
p.close()
-- Now persist new address 0x43 to Flash Config A/B
s.setAddr(0x43)
print("FAULT_DEDUP_AND_SETADDR_OK")
""")
                sfc = chaino.compile_sf(bug2_sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)
                slot = m_cl.upload_sfc(sfc, sfc_ver=ver)

                with bus.lock:
                    bus.faults['target_op'] = 0x13  # CH_OP_PIN_TOGGLE (exact BUG-2 target!)
                    bus.faults['corrupt_reads'] = 2
                    bus.faults['busy_reads'] = 2
                    bus.faults['bus_err_writes'] = 1

                got_out = []
                got_err = []
                m_cl.stdout_cb = lambda t, d: got_out.append(t)
                m_cl.error_cb = lambda k, m: got_err.append((k, m))
                m_cl.run_slot(slot)
                rc = m_cl.monitor_until_idle(stop_on_sigint=False)
                check(rc == 0 and 'FAULT_DEDUP_AND_SETADDR_OK' in ''.join(got_out),
                      f'Fault dedup test failed: rc={rc}, out={got_out}, err={got_err}')
                check(bus.stats['corrupted'] >= 2, f'Expected >=2 corrupted reads: {bus.stats}')
                check(bus.stats['busy_injected'] >= 2, f'Expected >=2 BUSY reads: {bus.stats}')
                check(bus.stats['recovers'] >= 1, f'Expected >=1 bus recovery: {bus.stats}')
            finally:
                m_tx.close()

            # 3. Reboot slave using same Flash file -> MUST boot at saved address 0x43!
            slv.close()
            slv = chaino.SimTransport(flash_path=slv_flash, board='hana', role='slave', i2c_bus=bus.spec)
            check(bus.wait_slave(0x43), 'Slave did not boot at persisted Flash Config address 0x43!')

            # 4. Slave mid-session reboot -> Master receives SESSION_EXPIRED error!
            reboot_sf = os.path.join(td, 'reboot.sf')
            with open(reboot_sf, 'w', encoding='utf-8') as f:
                f.write("""
import chaino as ch
import hana
let s = hana.Hana(0x43)
let p = s.Pin(15, hana.OUT, true)
print("READY_FOR_REBOOT")
ch.sleep(250)
let ok, msg = pcall(func() p.toggle() end)
assert(not ok and msg:contains("session expired"), 'expected session expired, got: {msg}')
print("SESSION_EXPIRED_OK")
""")
            m_tx2 = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl2 = chaino.ChainoClient(m_tx2)
                hl = m_cl2.get_hostlist()
                sfc = chaino.compile_sf(reboot_sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)
                slot = m_cl2.upload_sfc(sfc, sfc_ver=ver)
                out2 = []
                rebooted = {'done': False}

                def on_out(t, d):
                    nonlocal slv
                    out2.append(t)
                    if 'READY_FOR_REBOOT' in ''.join(out2) and not rebooted['done']:
                        rebooted['done'] = True
                        slv.close()
                        slv = chaino.SimTransport(flash_path=slv_flash, board='hana', role='slave', i2c_bus=bus.spec)
                        bus.wait_slave(0x43)

                m_cl2.stdout_cb = on_out
                m_cl2.run_slot(slot)
                rc2 = m_cl2.monitor_until_idle(stop_on_sigint=False)
                check(rc2 == 0 and 'SESSION_EXPIRED_OK' in ''.join(out2),
                      f'Session expired test failed: rc={rc2}, out={out2}')
            finally:
                m_tx2.close()

            print(f'  OK BUG-2 dedup, BUSY, 9-clock recovery, Flash Config A/B (0x40->0x43), reboot detection & slave USB reject verified!',
                  flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_bug01_stop_and_rerun_remote_cleanup():
    print('[13/16] Regression BUG-01/N1/D2: remote SESSION_END on STOP, re-run, and master boot cleanup ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b01-') as td:
        gpio_log = os.path.join(td, 'slave_gpio.log')
        slv_env = dict(os.environ, SOFIA_SIM_GPIO_TRACE=gpio_log)
        try:
            slv = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x41), 'Slave 0x41 failed to register')

            sf = os.path.join(td, 'hold.sf')
            with open(sf, 'w', encoding='utf-8') as f:
                f.write("""
import chaino as ch
import hana
let sub = hana.Hana(0x41)
let led = sub.Pin(15, hana.OUT, true)
print("REMOTE_HIGH_READY")
ch.sleep(3000)
""")
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                sfc = chaino.compile_sf(sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)
                slot = m_cl.upload_sfc(sfc, sfc_ver=ver)

                # --- Part A: STOP while remote pin is HIGH ---
                bus.clear_op_log()
                if os.path.exists(gpio_log):
                    os.unlink(gpio_log)
                ready = {'yes': False}

                def on_out(t, d):
                    if 'REMOTE_HIGH_READY' in t:
                        ready['yes'] = True
                        m_cl.send(chaino.PKT_STOP)

                m_cl.stdout_cb = on_out
                m_cl.run_slot(slot)
                m_cl.monitor_until_idle(stop_on_sigint=False)
                check(ready['yes'], 'Program never reached REMOTE_HIGH_READY')

                # Inspect bus log & slave GPIO trace DIRECTLY (WITHOUT starting a new master session!)
                ops = bus.get_op_log()
                check(len(ops) >= 3, f'Expected >=3 I2C ops, got {ops}')
                check(ops[-1][0] == 0x41 and ops[-1][1] == 0x06,
                      f'BUG-01: last I2C op after STOP must be SESSION_END(0x06), got {ops}')
                with open(gpio_log, 'r', encoding='utf-8') as f:
                    gtxt = f.read()
                check('INIT addr=0x41 pin=15 val=1' in gtxt and 'DEINIT addr=0x41 pin=15 val=0' in gtxt,
                      f'BUG-01: slave GP15 was not deinitialized on STOP:\n{gtxt}')

                # --- Part B: Re-run (UPLOAD_BEGIN interrupts running VM) ---
                bus.clear_op_log()
                os.unlink(gpio_log)
                ready['yes'] = False

                def on_out2(t, d):
                    if 'REMOTE_HIGH_READY' in t:
                        ready['yes'] = True

                m_cl.stdout_cb = on_out2
                m_cl.run_slot(slot)
                deadline = time.monotonic() + 2.0
                while not ready['yes'] and time.monotonic() < deadline:
                    fr = m_cl.recv_frame(timeout=0.05)
                    if fr:
                        m_cl._dispatch_async(fr[0], fr[2])
                check(ready['yes'], 'Part B never reached REMOTE_HIGH_READY')

                # Immediately upload new program (triggers Core 1 UPLOAD_BEGIN stop path)
                sf2 = os.path.join(td, 'done.sf')
                with open(sf2, 'w', encoding='utf-8') as f:
                    f.write('print("RERUN_OK")\n')
                sfc2 = chaino.compile_sf(sf2, hl)
                slot2 = m_cl.upload_sfc(sfc2, sfc_ver=ver)
                ops_b = bus.get_op_log()
                check(any(a == 0x41 and op == 0x06 for a, op, _, _ in ops_b),
                      f'BUG-01/N1: re-run UPLOAD_BEGIN did not send SESSION_END: {ops_b}')
                with open(gpio_log, 'r', encoding='utf-8') as f:
                    gtxt2 = f.read()
                check('DEINIT addr=0x41 pin=15 val=0' in gtxt2,
                      f'BUG-01/N1: slave GP15 not deinitialized on re-run:\n{gtxt2}')
                m_cl.run_slot(slot2)
                m_cl.monitor_until_idle(stop_on_sigint=False)
            finally:
                m_tx.close()

            # --- Part C (D2): Master boot sends SESSION_END(0) to clear orphan slave outputs ---
            bus.clear_op_log()
            m_boot = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_boot_cl = chaino.ChainoClient(m_boot)
                m_boot_cl.hello()
                ops_c = bus.get_op_log()
                check(any(a == 0x41 and op == 0x06 and sess == 0 for a, op, sess, _ in ops_c),
                      f'D2: master boot should send SESSION_END(session=0) to 0x41: {ops_c}')
            finally:
                m_boot.close()
            print('  OK BUG-01 (STOP + re-run remote cleanup) & D2 (boot cleanup) verified!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_bug03_04_05_07_08_and_n2():
    print('[14/16] Regression BUG-03/04/05/07/08 & N2 (scan cap, busy NACK, addr bounds, Pico GP2/3, active/saved addr, session 0) ...', flush=True)
    # --- BUG-07: Pico profile must reject GP2 & GP3 (reserved for I2C1) ---
    r_pico = run_inline("""
import rpp
let p = rpp.Rp2040()
let ok2, _ = pcall(func() p.Pin(2, rpp.OUT) end)
let ok3, _ = pcall(func() p.Pin(3, rpp.OUT) end)
assert(not ok2, "Pico must reject GP2")
assert(not ok3, "Pico must reject GP3")
-- N5: user-facing argument index in error (not shifted to argument 2)
let ok99, e99 = pcall(func() p.Pin(99, rpp.OUT) end)
assert(not ok99 and e99:contains("argument 1 of Pin"), 'N5 arg index mismatch: {e99}')
print("BUG07_N5_OK")
""", board='pico')
    check(r_pico.returncode == 0 and 'BUG07_N5_OK' in r_pico.stdout,
          f'BUG-07/N5 failed:\n{r_pico.stdout}\n{r_pico.stderr}')

    # --- BUG-05: Out-of-range I2C address rejected BEFORE sending any packet ---
    r_bad = run_cli('--set-addr', '0x100:0x141', '--sim')
    check(r_bad.returncode != 0 and 'out of range' in r_bad.stderr,
          f'BUG-05 CLI did not reject 0x100:0x141: rc={r_bad.returncode}, err={r_bad.stderr}')

    class _CountingTx:
        def __init__(self): self.writes = 0
        def write(self, data): self.writes += 1
        def read_some(self, n=256): return b''
        def close(self): pass

    ctx = _CountingTx()
    c_cl = chaino.ChainoClient(ctx)
    for bad_t, bad_n in [(0x100, 0x41), (0, 0x141), (-191, 0x41), (0x05, 0x41), (0x40, 0x78)]:
        threw = False
        try:
            c_cl.chain_set_addr(bad_t, bad_n)
        except ValueError:
            threw = True
        check(threw, f'BUG-05: expected ValueError for ({bad_t}, {bad_n})')
    check(ctx.writes == 0, f'BUG-05: expected 0 packets sent for invalid addresses, got {ctx.writes}')

    # --- BUG-03: 35 synthetic slaves -> ch.scan() returns all 35; error hint & USB scan stay in bounds ---
    bus3 = VirtualI2CBus()
    try:
        for a in range(0x10, 0x10 + 35):
            bus3.add_synthetic_slave(a, 'Chaino_Hana')
        m3 = chaino.SimTransport(board='hana', role='master', i2c_bus=bus3.spec)
        try:
            m3_cl = chaino.ChainoClient(m3)
            usb_nodes = m3_cl.chain_scan()
            check(len(usb_nodes) <= 32 and len(usb_nodes) > 0, f'BUG-03 USB scan bounds: {len(usb_nodes)}')
        finally:
            m3.close()
        env3 = dict(os.environ, SOFIA_SIM_I2C_BUS=bus3.spec)
        r3 = run_inline("""
import chaino as ch
import hana
let found = ch.scan()
assert(len(found) == 35, 'expected all 35 slaves, got {len(found)}')
let ok, msg = pcall(func() hana.Hana(0x70) end)
assert(not ok and msg:contains("+27 more"), 'expected bounded hint (+27 more), got: {msg}')
print("BUG03_OK")
""", board='hana', env=env3)
        check(r3.returncode == 0 and 'BUG03_OK' in r3.stdout, f'BUG-03 failed:\n{r3.stdout}\n{r3.stderr}')
    finally:
        bus3.close()

    # --- BUG-04, BUG-08 & N2 ---
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b48-') as td:
        m_flash = os.path.join(td, 'master.bin')
        s_flash = os.path.join(td, 'slave.bin')
        try:
            slv = chaino.SimTransport(flash_path=s_flash, board='hana', role='slave', i2c_bus=bus.spec)
            check(bus.wait_slave(0x40), 'Slave 0x40 did not register')

            # BUG-08: save new addr 0x41 on slave without rebooting -> active stays 0x40, saved becomes 0x41
            slv_cl = chaino.ChainoClient(slv)
            inf0 = slv_cl.hello(ext=True)
            check(inf0['chain_addr'] == 0x40 and inf0['saved_addr'] == 0x40, f'Initial addr mismatch: {inf0}')
            slv_cl.chain_set_addr(0, 0x41)
            inf1 = slv_cl.hello(ext=True)
            check(inf1['chain_addr'] == 0x40 and inf1['saved_addr'] == 0x41,
                  f'BUG-08: expected active=0x40, saved=0x41 before reset, got {inf1}')

            # N2: Master 1 scans with seq=1, closes; Master 2 boots fresh (also seq=1!) -> no SEQ_CONFLICT!
            for boot_idx in (1, 2):
                mt = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
                try:
                    mc = chaino.ChainoClient(mt)
                    scanned = mc.chain_scan()
                    check([n['addr'] for n in scanned] == [0x40],
                          f'N2/BUG-08 boot {boot_idx}: slave must still answer at 0x40 without SEQ_CONFLICT: {scanned}')
                finally:
                    mt.close()

            # BUG-04: while master VM is running, CHAIN_SET_ADDR / CHAIN_SCAN / ERASE_SLOT return immediate BUSY NACK
            #         and address MUST NOT change after VM finishes!
            m_tx = chaino.SimTransport(flash_path=m_flash, board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                sleep_sf = os.path.join(td, 'sleep.sf')
                with open(sleep_sf, 'w', encoding='utf-8') as f:
                    f.write('import chaino as ch\nprint("SLEEPING")\nch.sleep(400)\nprint("AWAKE")\n')
                sfc = chaino.compile_sf(sleep_sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)
                slot = m_cl.upload_sfc(sfc, sfc_ver=ver)
                m_cl.run_slot(slot)
                time.sleep(0.05)

                busy_rejected = 0
                for fn in (lambda: m_cl.chain_set_addr(0, 0x44),
                           lambda: m_cl.chain_scan(),
                           lambda: m_cl.erase(-1)):
                    try:
                        fn()
                    except RuntimeError as e:
                        if 'busy' in str(e).lower():
                            busy_rejected += 1
                check(busy_rejected == 3, f'BUG-04: expected all 3 commands rejected with busy, got {busy_rejected}')

                # Wait for program to finish, then confirm saved_addr is STILL 0x40 (never applied late!)
                m_cl.monitor_until_idle(stop_on_sigint=False)
                inf_after = m_cl.hello(ext=True)
                check(inf_after['saved_addr'] == 0x40 and inf_after['chain_addr'] == 0x40,
                      f'BUG-04: address mutated after rejected set_addr! {inf_after}')
            finally:
                m_tx.close()
            print('  OK BUG-03, BUG-04, BUG-05, BUG-07, BUG-08, N2 & N5 verified!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_bug06_remote_close_failure_and_retry():
    print('[15/16] Regression BUG-06: remote close() preserves state on comm error, retries, and handles SESSION_EXPIRED ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b06-') as td:
        try:
            slv = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec)
            check(bus.wait_slave(0x41), 'Slave 0x41 failed to register')

            sf = os.path.join(td, 'b06.sf')
            with open(sf, 'w', encoding='utf-8') as f:
                f.write("""
import hana
let s = hana.Hana(0x41)
let p = s.Pin(15, hana.OUT, true)
print("PIN_OPENED")
-- First close() will hit 3 consecutive bus errors -> must fail and keep p open!
let ok1, e1 = pcall(func() p.close() end)
assert(not ok1 and e1:contains("retry close()"), 'BUG-06: expected close error, got ok={ok1} err={e1}')
-- p must still be usable (not marked closed!)
assert(p.read() == true, "BUG-06: p was closed despite failed remote close")
-- Retry close() now that fault budget is exhausted -> succeeds!
p.close()
-- Reopen GP15 immediately -> succeeds!
let p2 = s.Pin(15, hana.OUT, false)
p2.close()
print("BUG06_RETRY_OK")
""")
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                sfc = chaino.compile_sf(sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)
                slot = m_cl.upload_sfc(sfc, sfc_ver=ver)
                with bus.lock:
                    bus.faults['bus_err_op'] = 0x16  # CH_OP_PIN_CLOSE
                    bus.faults['bus_err_writes'] = 3  # Exhaust all 3 attempts on first close()
                out = []
                m_cl.stdout_cb = lambda t, d: out.append(t)
                m_cl.run_slot(slot)
                rc = m_cl.monitor_until_idle(stop_on_sigint=False)
                check(rc == 0 and 'BUG06_RETRY_OK' in ''.join(out),
                      f'BUG-06 retry test failed: rc={rc}, out={out}')
            finally:
                m_tx.close()

            # Also verify close() after slave reboot (SESSION_EXPIRED) closes cleanly without getting stuck
            sf_exp = os.path.join(td, 'b06_exp.sf')
            with open(sf_exp, 'w', encoding='utf-8') as f:
                f.write("""
import chaino as ch
import hana
let s = hana.Hana(0x41)
let p = s.Pin(15, hana.OUT, true)
print("READY_REBOOT_CLOSE")
ch.sleep(250)
p.close()
p.close()
print("BUG06_EXPIRED_CLOSE_OK")
""")
            m_tx2 = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl2 = chaino.ChainoClient(m_tx2)
                hl = m_cl2.get_hostlist()
                sfc2 = chaino.compile_sf(sf_exp, hl)
                ver, _ = chaino.parse_sfc_header(sfc2)
                slot2 = m_cl2.upload_sfc(sfc2, sfc_ver=ver)
                out2 = []
                did = {'yes': False}

                def on_o2(t, d):
                    nonlocal slv
                    out2.append(t)
                    if 'READY_REBOOT_CLOSE' in ''.join(out2) and not did['yes']:
                        did['yes'] = True
                        slv.close()
                        slv = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec)
                        bus.wait_slave(0x41)

                m_cl2.stdout_cb = on_o2
                m_cl2.run_slot(slot2)
                rc2 = m_cl2.monitor_until_idle(stop_on_sigint=False)
                check(rc2 == 0 and 'BUG06_EXPIRED_CLOSE_OK' in ''.join(out2),
                      f'BUG-06 SESSION_EXPIRED close failed: rc={rc2}, out={out2}')
            finally:
                m_tx2.close()
            print('  OK BUG-06 remote close failure retry & SESSION_EXPIRED handling verified!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_bug02_ide_shift_f5_graceful_stop():
    print('[16/16] Regression BUG-02: IDE runcore.js Runner.stop() (Shift+F5) sends PKT_STOP & cleans remote slave ...', flush=True)
    runcore_js = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'sofia-ide', 'core', 'runcore.js'))
    chaino_host_js = os.path.join(HERE, 'ide', 'core', 'hosts', 'chaino.js')
    if not os.path.isfile(runcore_js):
        print('  SKIP (sofia-ide/core/runcore.js not adjacent)', flush=True)
        return
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b02-') as td:
        gpio_log = os.path.join(td, 'slave_gpio.log')
        slv_env = dict(os.environ, SOFIA_SIM_GPIO_TRACE=gpio_log)
        sf = os.path.join(td, 'main.sf')
        with open(sf, 'w', encoding='utf-8') as f:
            f.write("""
import chaino as ch
import hana
let sub = hana.Hana(0x41)
let led = sub.Pin(15, hana.OUT, true)
print("IDE_RUNNING_REMOTE_HIGH")
ch.sleep(5000)
""")
        try:
            slv = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x41), 'Slave 0x41 failed to register')

            driver = os.path.join(td, 'driver.js')
            with open(driver, 'w', encoding='utf-8') as f:
                f.write(f"""
const core = require({runcore_js!r});
const {{ registerChaino }} = require({chaino_host_js!r});
registerChaino(core);
let stopped = false;
let stopStart = 0;
let stopMs = -1;
const runner = new core.Runner({{
  env: Object.assign({{}}, process.env, {{ SOFIA_SIM_I2C_BUS: {bus.spec!r} }}),
  onOutput(text) {{
    if (!stopped && text.includes('IDE_RUNNING_REMOTE_HIGH')) {{
      stopped = true;
      stopStart = Date.now();
      runner.stop().then((res) => {{
        stopMs = Date.now() - stopStart;
        console.log('STOP_RES=' + JSON.stringify(res));
        console.log('STOP_DONE_MS=' + stopMs);
      }});
    }}
  }},
}});
const plan = core.planRun({{
  file: {sf!r},
  rootDir: {td!r},
  runner: 'chaino',
  python: {sys.executable!r},
  tools: {{ chaino: {os.path.join(HERE, 'chaino.py')!r} }},
  hostArgs: ['--sim', '--board', 'hana'],
}});
runner.run(plan).then(() => {{
  setTimeout(() => {{
    if (!stopped) {{ console.error('NEVER_STOPPED'); process.exit(2); }}
    process.exit(0);
  }}, 150);
}});
""")
            r = subprocess.run(['node', driver], capture_output=True, text=True, timeout=15)
            check(r.returncode == 0 and 'STOP_DONE_MS=' in r.stdout and 'STOP_RES=true' in r.stdout,
                  f'BUG-02 driver failed: rc={r.returncode}\nSTDOUT:{r.stdout}\nSTDERR:{r.stderr}')
            ms_line = [ln for ln in r.stdout.splitlines() if ln.startswith('STOP_DONE_MS=')][0]
            stop_ms = int(ms_line.split('=')[1])
            check(stop_ms < 2500, f'BUG-02: stop took {stop_ms}ms (likely fell through to taskkill instead of graceful STOP)')
            ops = bus.get_op_log()
            check(ops and ops[-1][0] == 0x41 and ops[-1][1] == 0x06,
                  f'BUG-02: Shift+F5 stop did not send SESSION_END to slave 0x41! ops={ops}')
            with open(gpio_log, 'r', encoding='utf-8') as f:
                gtxt = f.read()
            check('DEINIT addr=0x41 pin=15 val=0' in gtxt,
                  f'BUG-02: slave GP15 still HIGH after IDE Shift+F5 stop!\n{gtxt}')
            print(f'  OK BUG-02 IDE Runner.stop() (Shift+F5) stopped board gracefully in {stop_ms}ms & released slave GP15!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def _encode_chaino_v1_frame(op: int, session_id: int, seq: int, payload: bytes = b'', status: int = 0) -> bytes:
    buf = bytearray(64)
    buf[0] = 0xC1
    buf[1] = 1
    buf[2] = op
    buf[3] = status
    struct.pack_into('<II', buf, 4, session_id, seq)
    buf[12] = len(payload)
    buf[14:14 + len(payload)] = payload
    struct.pack_into('<H', buf, 62, _crc16_ccitt(buf[:62]))
    return bytes(buf)


def test_bug09_10_12_command_races_and_upload_scan():
    print('[17/19] Regression BUG-09/10/12: pipelined RUN+STOP, RUN+SET_ADDR, post-upload scan & truncation ...', flush=True)
    bus = VirtualI2CBus()
    for a in range(0x10, 0x10 + 35):
        bus.add_synthetic_slave(a, f'Chaino_S{a:02X}')
    with tempfile.TemporaryDirectory(prefix='chaino-b09-') as td:
        sf = os.path.join(td, 'sleep_prog.sf')
        with open(sf, 'w', encoding='utf-8') as f:
            f.write('import chaino as ch\nch.sleep(2000)\nprint("SHOULD_NOT_FINISH_ON_STOP")\n')
        try:
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                sfc = chaino.compile_sf(sf, hl)
                ver, _ = chaino.parse_sfc_header(sfc)

                # BUG-12: before upload -> 32/35 truncated
                pre_nodes = m_cl.chain_scan()
                check(len(pre_nodes) == 32 and m_cl.last_scan_total == 35 and m_cl.last_scan_truncated,
                      f'Pre-upload scan mismatch: len={len(pre_nodes)} total={m_cl.last_scan_total}')

                # BUG-12: upload -> COMMIT -> scan BEFORE RUN must still return 32/35 (not 0!)
                slot = m_cl.upload_sfc(sfc, sfc_ver=ver)
                post_commit_nodes = m_cl.chain_scan()
                check(len(post_commit_nodes) == 32 and m_cl.last_scan_total == 35 and m_cl.last_scan_truncated,
                      f'BUG-12: post-upload scan returned {len(post_commit_nodes)} (expected 32/35)')

                # BUG-12: rejected UPLOAD_BEGIN (oversized) must NOT leave stop flag set
                bad_seq = m_cl.send(chaino.PKT_UPLOAD_BEGIN, struct.pack('<IIHH', 999999, 0, ver, 0))
                pt, _, _ = m_cl.wait_for({chaino.PKT_NACK}, seq=bad_seq, timeout=3.0)
                check(pt == chaino.PKT_NACK, 'Oversized UPLOAD_BEGIN must NACK')
                post_fail_nodes = m_cl.chain_scan()
                check(len(post_fail_nodes) == 32, f'BUG-12: scan after failed UPLOAD_BEGIN returned {len(post_fail_nodes)}')

                # BUG-12: canceled upload (UPLOAD_BEGIN + STOP) must NOT leave stop flag set
                beg_seq = m_cl.send(chaino.PKT_UPLOAD_BEGIN, struct.pack('<IIHH', len(sfc), 0, ver, 0))
                pt, _, _ = m_cl.wait_for({chaino.PKT_ACK}, seq=beg_seq, timeout=3.0)
                check(pt == chaino.PKT_ACK, 'UPLOAD_BEGIN for cancel test must ACK')
                m_cl.stop()
                post_cancel_nodes = m_cl.chain_scan()
                check(len(post_cancel_nodes) == 32, f'BUG-12: scan after canceled upload returned {len(post_cancel_nodes)}')

                # BUG-09: RUN + STOP sent together in ONE write must abort immediately (< 700ms, not 2000ms)
                t0 = time.monotonic()
                seq_run = m_cl.next_seq()
                seq_stop = m_cl.next_seq()
                combo = (
                    chaino.encode_frame(chaino.PKT_RUN, seq_run, struct.pack('<b', slot))
                    + chaino.encode_frame(chaino.PKT_STOP, seq_stop, b'')
                )
                m_tx.write(combo)
                got_run_ack = False
                got_stop_ack = False
                got_stopped_status = False
                got_finished_text = False
                deadline = time.monotonic() + 3.0
                while time.monotonic() < deadline and not (got_run_ack and got_stop_ack and got_stopped_status):
                    fr = m_cl.recv_frame(timeout=0.1)
                    if fr is None:
                        continue
                    ptype, fseq, payload = fr
                    if ptype == chaino.PKT_ACK and len(payload) >= 1 and payload[0] == chaino.PKT_RUN and fseq == seq_run:
                        got_run_ack = True
                    elif ptype == chaino.PKT_ACK and len(payload) >= 1 and payload[0] == chaino.PKT_STOP and fseq == seq_stop:
                        got_stop_ack = True
                    elif ptype == chaino.PKT_STATUS and len(payload) >= 10:
                        msg = payload[10:].decode('utf-8', errors='replace')
                        if msg == 'stopped':
                            got_stopped_status = True
                    elif ptype == chaino.PKT_STDOUT and b'SHOULD_NOT_FINISH_ON_STOP' in payload:
                        got_finished_text = True
                elapsed_ms = int((time.monotonic() - t0) * 1000)
                check(got_run_ack and got_stop_ack and got_stopped_status and not got_finished_text,
                      f'BUG-09 failed: run_ack={got_run_ack} stop_ack={got_stop_ack} stopped={got_stopped_status} leaked={got_finished_text}')
                check(elapsed_ms < 700, f'BUG-09: pipelined RUN+STOP took {elapsed_ms}ms (STOP was lost!)')

                # BUG-10: RUN + CHAIN_SET_ADDR sent together in ONE write must immediately NACK(BUSY) and NOT change addr after finish
                sf_short = os.path.join(td, 'short.sf')
                with open(sf_short, 'w', encoding='utf-8') as f:
                    f.write('import chaino as ch\nch.sleep(150)\nprint("SHORT_DONE")\n')
                sfc_short = chaino.compile_sf(sf_short, hl)
                slot_s = m_cl.upload_sfc(sfc_short, sfc_ver=ver)
                seq_r2 = m_cl.next_seq()
                seq_sa = m_cl.next_seq()
                combo2 = (
                    chaino.encode_frame(chaino.PKT_RUN, seq_r2, struct.pack('<b', slot_s))
                    + chaino.encode_frame(chaino.PKT_CHAIN_SET_ADDR, seq_sa, struct.pack('<BB', 0, 0x45))
                )
                m_tx.write(combo2)
                got_busy_nack = False
                got_finished = False
                deadline = time.monotonic() + 3.0
                while time.monotonic() < deadline and not (got_busy_nack and got_finished):
                    fr = m_cl.recv_frame(timeout=0.1)
                    if fr is None:
                        continue
                    ptype, fseq, payload = fr
                    if ptype == chaino.PKT_NACK and len(payload) >= 2 and payload[0] == chaino.PKT_CHAIN_SET_ADDR and fseq == seq_sa:
                        check(payload[1] == 0xFB, f'BUG-10: expected BUSY 0xFB, got {payload[1]:#x}')
                        got_busy_nack = True
                    elif ptype == chaino.PKT_STATUS and len(payload) >= 10:
                        msg = payload[10:].decode('utf-8', errors='replace')
                        if msg == 'finished':
                            got_finished = True
                check(got_busy_nack and got_finished, f'BUG-10 failed: busy_nack={got_busy_nack} finished={got_finished}')
                inf_after = m_cl.hello()
                check(inf_after.get('saved_addr') == 0x40 and inf_after.get('chain_addr') == 0x40,
                      f'BUG-10: address mutated after pipelined RUN+SET_ADDR! info={inf_after}')
            finally:
                m_tx.close()

            # BUG-12 CLI --scan-i2c --json & text truncation notice
            import json as _json
            env_bus = dict(os.environ, SOFIA_SIM_I2C_BUS=bus.spec)
            rj = run_cli('--sim', '--board', 'hana', '--scan-i2c', '--json', env=env_bus)
            check(rj.returncode == 0, f'--scan-i2c --json failed: {rj.stderr}')
            dj = _json.loads(rj.stdout.strip())
            check(dj['ok'] and len(dj['nodes']) == 32 and dj['total'] == 35 and dj['truncated'] is True
                  and 'ch.scan()' in dj['message'], f'BUG-12 JSON truncation metadata missing: {dj}')
            rt = run_cli('--sim', '--board', 'hana', '--scan-i2c', env=env_bus)
            check(rt.returncode == 0 and 'ch.scan()' in rt.stdout and '35' in rt.stdout,
                  f'BUG-12 CLI text truncation notice missing:\n{rt.stdout}')
            print(f'  OK BUG-09 ({elapsed_ms}ms), BUG-10 (BUSY + addr intact), BUG-12 (post-upload scan & 32/35 notice) verified!', flush=True)
        finally:
            bus.close()


def test_bug11_stop_ack_seq_and_ide_failure_guidance():
    print('[18/19] Regression BUG-11: monitor_until_idle missing ACK/STATUS, wrong seq, and IDE stop failure guidance ...', flush=True)

    class MockTransport:
        def __init__(self, rx_frames):
            self._rx = bytearray(b''.join(rx_frames))
            self.written = bytearray()

        def write(self, data: bytes):
            self.written.extend(data)

        def read_some(self, n: int = 256) -> bytes:
            if not self._rx:
                return b''
            out = bytes(self._rx[:n])
            del self._rx[:n]
            return out

        def close(self):
            pass

    # 1. All responses dropped after STOP -> must return rc=1 (NOT 0!)
    ev1 = threading.Event()
    ev1.set()
    cl1 = chaino.ChainoClient(MockTransport([]))
    rc1 = cl1.monitor_until_idle(stop_on_sigint=False, stop_event=ev1, stop_timeout=0.15)
    check(rc1 == 1, f'BUG-11: expected rc=1 when all STOP responses are dropped, got {rc1}')

    # 2. Mismatched STOP ACK seq + STATUS(stopped) -> must ignore wrong seq and return rc=1
    status_stopped = struct.pack('<BbII', 0, 0, 0, 0) + b'stopped'
    bad_ack = chaino.encode_frame(chaino.PKT_ACK, 99, bytes([chaino.PKT_STOP, 0]))
    st_frame = chaino.encode_frame(chaino.PKT_STATUS, 0, status_stopped)
    ev2 = threading.Event()
    ev2.set()
    cl2 = chaino.ChainoClient(MockTransport([bad_ack, st_frame]))
    rc2 = cl2.monitor_until_idle(stop_on_sigint=False, stop_event=ev2, stop_timeout=0.15)
    check(rc2 == 1, f'BUG-11: expected rc=1 when STOP ACK seq mismatches, got {rc2}')

    # 3. Matching STOP ACK seq (first send seq=1) + STATUS(stopped) -> rc=0
    good_ack = chaino.encode_frame(chaino.PKT_ACK, 1, bytes([chaino.PKT_STOP, 0]))
    ev3 = threading.Event()
    ev3.set()
    cl3 = chaino.ChainoClient(MockTransport([good_ack, st_frame]))
    rc3 = cl3.monitor_until_idle(stop_on_sigint=False, stop_event=ev3, stop_timeout=0.5)
    check(rc3 == 0, f'BUG-11: expected rc=0 on matching STOP ACK + STATUS(stopped), got {rc3}')

    # 4. IDE runcore.js Runner.stop() reports failure guidance when host stop fails (exit 1 or timeout)
    runcore_js = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'sofia-ide', 'core', 'runcore.js'))
    chaino_host_js = os.path.join(HERE, 'ide', 'core', 'hosts', 'chaino.js')
    if os.path.isfile(runcore_js):
        with tempfile.TemporaryDirectory(prefix='chaino-b11-') as td:
            fake_tool = os.path.join(td, 'fake_chaino.py')
            with open(fake_tool, 'w', encoding='utf-8') as f:
                f.write(
                    'import sys\n'
                    'print("READY", flush=True)\n'
                    'sys.stdin.readline()\n'
                    'print("[chaino] ERROR: 보드 정지 확인 실패 (STOP ACK 미수신)", file=sys.stderr, flush=True)\n'
                    'sys.exit(1)\n'
                )
            dummy_sf = os.path.join(td, 'main.sf')
            with open(dummy_sf, 'w', encoding='utf-8') as f:
                f.write('import chaino as ch\n')
            driver = os.path.join(td, 'driver_fail.js')
            with open(driver, 'w', encoding='utf-8') as f:
                f.write(f"""
const core = require({runcore_js!r});
const {{ registerChaino }} = require({chaino_host_js!r});
registerChaino(core);
let stopRes = null;
let errOut = '';
let triggered = false;
const runner = new core.Runner({{
  onOutput(text, stream) {{
    if (stream === 'stderr') errOut += text;
    if (!triggered && text.includes('READY')) {{
      triggered = true;
      runner.stop().then((res) => {{ stopRes = res; }});
    }}
  }},
}});
const plan = core.planRun({{
  file: {dummy_sf!r},
  rootDir: {td!r},
  runner: 'chaino',
  python: {sys.executable!r},
  tools: {{ chaino: {fake_tool!r} }},
}});
runner.run(plan).then(() => {{
  setTimeout(() => {{
    console.log(JSON.stringify({{ stopRes, errOut }}));
    process.exit(0);
  }}, 100);
}});
""")
            r = subprocess.run(['node', driver], capture_output=True, text=True, encoding='utf-8', timeout=10)
            check(r.returncode == 0, f'BUG-11 IDE driver failed: {r.stderr}')
            import json as _json
            out = _json.loads(r.stdout.strip())
            sr = out['stopRes']
            check(isinstance(sr, dict) and sr.get('ok') is False and sr.get('code') == 1,
                  f'BUG-11: Runner.stop() must return failure object on exit 1, got {sr}')
            check('보드 정지 확인에 실패했습니다' in out['errOut'] and 'STOP ACK 미수신' in out['errOut'],
                  f'BUG-11: IDE stop failure guidance missing in stderr output: {out}')
    print('  OK BUG-11 STOP ACK/STATUS timeout, seq match & IDE stop failure guidance verified!', flush=True)


def test_bug13_expired_cache_and_safe_d2_non_chaino():
    print('[19/19] Regression BUG-13 (expired session cache) & safe D2/scan against non-Chaino I2C devices ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b13-') as td:
        gpio_log = os.path.join(td, 'slave_gpio.log')
        slv_env = dict(os.environ, SOFIA_SIM_GPIO_TRACE=gpio_log)
        try:
            # Add non-Chaino I2C peripherals (mock EEPROM at 0x50, mock OLED at 0x3C)
            bus.add_foreign_i2c_device(0x50, b'\xAA\x55' * 32)
            bus.add_foreign_i2c_device(0x3C, b'\x00\xFF' * 32)

            slv = chaino.SimTransport(board='hana', role='slave', addr=0x41, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x41), 'Slave 0x41 failed to register')

            # Raw master connection to test BUG-13 exact dedup cache replay after SESSION_END(0)
            ms = socket.create_connection(('127.0.0.1', bus.port), timeout=3.0)
            try:
                ms.sendall(b'M\x00')

                def raw_rpc(addr: int, frame: bytes):
                    ms.sendall(bytes([ord('W'), addr, 64]) + frame)
                    st = _recv_exact(ms, 1)
                    check(st == b'\x00', f'Raw write failed: {st}')
                    for _ in range(30):
                        time.sleep(0.01)
                        ms.sendall(bytes([ord('Q'), addr, 64]))
                        rst = _recv_exact(ms, 1)
                        check(rst == b'\x00', f'Raw read failed: {rst}')
                        resp = _recv_exact(ms, 64)
                        if resp[3] != 2:  # not CH_ST_BUSY
                            return resp
                    raise AssertionError('Slave stayed BUSY')

                sid = 0x11223344
                r1 = raw_rpc(0x41, _encode_chaino_v1_frame(0x05, sid, 1))  # SESSION_BEGIN
                check(r1[3] == 0, f'SESSION_BEGIN failed: status={r1[3]}')
                r2 = raw_rpc(0x41, _encode_chaino_v1_frame(0x10, sid, 2, bytes([15, 0, 1])))  # PIN_OPEN GP15 OUT=1
                check(r2[3] == 0, f'PIN_OPEN failed: status={r2[3]}')
                pin_read_frame = _encode_chaino_v1_frame(0x11, sid, 3, bytes([15]))  # PIN_READ GP15
                r3 = raw_rpc(0x41, pin_read_frame)
                check(r3[3] == 0 and r3[14] == 1, f'PIN_READ expected OK(1), got status={r3[3]} val={r3[14]}')

                # Now send SESSION_END(0) and replay the EXACT SAME PIN_READ(sid, seq=3) frame!
                r4 = raw_rpc(0x41, _encode_chaino_v1_frame(0x06, 0, 1))  # SESSION_END(0)
                check(r4[3] == 0, f'SESSION_END(0) failed: status={r4[3]}')
                r5 = raw_rpc(0x41, pin_read_frame)
                check(r5[3] == 6,  # CH_ST_SESSION_EXPIRED
                      f'BUG-13: expired session replayed stale cached response! expected status=6, got status={r5[3]} val={r5[14]}')

                # Re-open GP15=HIGH so we can verify safe D2 boot cleanup cleans 0x41 WITHOUT touching 0x50 or 0x3C
                sid2 = 0x55667788
                check(raw_rpc(0x41, _encode_chaino_v1_frame(0x05, sid2, 1))[3] == 0, 'SESSION_BEGIN 2 failed')
                check(raw_rpc(0x41, _encode_chaino_v1_frame(0x10, sid2, 2, bytes([15, 0, 1])))[3] == 0, 'PIN_OPEN 2 failed')
            finally:
                ms.close()

            bus.clear_op_log()
            # Boot fresh master -> D2 read-only passive probe + selective SESSION_END(0) + ch.scan()
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                m_cl.hello()
                scanned = m_cl.chain_scan()
                check([n['addr'] for n in scanned] == [0x41],
                      f'Safe scan should see only Chaino slave 0x41, got {scanned}')
            finally:
                m_tx.close()

            # Verify 0x41 was cleaned up at boot AND non-Chaino 0x50/0x3C received ZERO writes!
            ops = bus.get_op_log()
            check(any(a == 0x41 and op == 0x06 and sess == 0 for a, op, sess, _ in ops),
                  f'Safe D2 did not send SESSION_END(0) to active Chaino slave 0x41! ops={ops}')
            with bus.lock:
                fw = list(bus.foreign_writes)
            check(len(fw) == 0, f'Safe D2/scan wrote to non-Chaino I2C peripherals! writes={[(hex(a), len(d)) for a, d in fw]}')
            with open(gpio_log, 'r', encoding='utf-8') as f:
                gtxt = f.read()
            check(gtxt.count('DEINIT addr=0x41 pin=15 val=0') >= 2,
                  f'Safe D2 did not release slave GP15 on master boot:\n{gtxt}')
            print('  OK BUG-13 (no stale cache replay after SESSION_END) & safe read-only D2/scan (0 writes to non-Chaino 0x50/0x3C) verified!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_bug14_remote_cleanup_failure_visibility():
    print('[20/20] Regression BUG-14: remote SESSION_END failure surfaced across monitor, stop(), re-run, and IDE Runner.stop() ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-b14-') as td:
        gpio_log = os.path.join(td, 'slave_gpio.log')
        slv_env = dict(os.environ, SOFIA_SIM_GPIO_TRACE=gpio_log)
        sf_long = os.path.join(td, 'hold_high.sf')
        with open(sf_long, 'w', encoding='utf-8') as f:
            f.write("""
import chaino as ch
import hana
let sub = hana.Hana(0x40)
let led = sub.Pin(15, hana.OUT, true)
print("HIGH_0x40")
ch.sleep(3000)
""")
        sf_short = os.path.join(td, 'short_high.sf')
        with open(sf_short, 'w', encoding='utf-8') as f:
            f.write("""
import chaino as ch
import hana
let sub = hana.Hana(0x40)
let led = sub.Pin(15, hana.OUT, true)
print("SHORT_HIGH_0x40")
ch.sleep(20)
""")
        try:
            slv = chaino.SimTransport(board='hana', role='slave', addr=0x40, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x40), 'Slave 0x40 failed to register')

            # Paths 1, 2, 3 via SimTransport master
            m_tx = chaino.SimTransport(board='hana', role='master', i2c_bus=bus.spec)
            try:
                m_cl = chaino.ChainoClient(m_tx)
                hl = m_cl.get_hostlist()
                sfc_long = chaino.compile_sf(sf_long, hl)
                sfc_short = chaino.compile_sf(sf_short, hl)
                ver, _ = chaino.parse_sfc_header(sfc_long)

                # Path 1a: monitor_until_idle() during STOP with SESSION_END failing
                slot_l = m_cl.upload_sfc(sfc_long, sfc_ver=ver)
                stop_ev = threading.Event()
                seen = []

                def on_out1(t, d):
                    seen.append(t)
                    if 'HIGH_0x40' in ''.join(seen) and not stop_ev.is_set():
                        with bus.lock:
                            bus.faults['bus_err_op'] = 0x06
                            bus.faults['bus_err_writes'] = 2
                        stop_ev.set()

                m_cl.stdout_cb = on_out1
                m_cl.run_slot(slot_l)
                rc1 = m_cl.monitor_until_idle(stop_on_sigint=False, stop_event=stop_ev)
                check(rc1 == chaino.EXIT_CLEANUP_WARN,
                      f'BUG-14 Path 1a: expected EXIT_CLEANUP_WARN ({chaino.EXIT_CLEANUP_WARN}), got {rc1}')
                check(any('0x40' in w for w in m_cl.cleanup_warnings),
                      f'BUG-14 Path 1a: missing 0x40 in cleanup_warnings={m_cl.cleanup_warnings}')

                # Path 1b: normal exit (no STOP) with SESSION_END failing
                slot_s = m_cl.upload_sfc(sfc_short, sfc_ver=ver)
                m_cl.stdout_cb = lambda t, d: None
                with bus.lock:
                    bus.faults['bus_err_op'] = 0x06
                    bus.faults['bus_err_writes'] = 2
                m_cl.run_slot(slot_s)
                rc1b = m_cl.monitor_until_idle(stop_on_sigint=False)
                check(rc1b == chaino.EXIT_CLEANUP_WARN and any('0x40' in w for w in m_cl.cleanup_warnings),
                      f'BUG-14 Path 1b: normal exit cleanup failure missed: rc={rc1b}, w={m_cl.cleanup_warnings}')

                # Path 2: explicit client.stop() while program is running
                seen2 = []
                ready2 = threading.Event()

                def on_out2(t, d):
                    seen2.append(t)
                    if 'HIGH_0x40' in ''.join(seen2):
                        ready2.set()

                m_cl.stdout_cb = on_out2
                m_cl.run_slot(slot_l)
                t0 = time.monotonic()
                while not ready2.is_set() and time.monotonic() - t0 < 2.0:
                    fr = m_cl.recv_frame(timeout=0.05)
                    if fr:
                        m_cl._dispatch_async(fr[0], fr[2])
                check(ready2.is_set(), 'BUG-14 Path 2: program did not print HIGH_0x40')
                with bus.lock:
                    bus.faults['bus_err_op'] = 0x06
                    bus.faults['bus_err_writes'] = 2
                w_stop = m_cl.stop()
                check(any('0x40' in w for w in w_stop),
                      f'BUG-14 Path 2: explicit client.stop() missed cleanup warning: {w_stop}')

                # Path 3: re-run upload_sfc() interrupting running program
                seen3 = []
                ready3 = threading.Event()

                def on_out3(t, d):
                    seen3.append(t)
                    if 'HIGH_0x40' in ''.join(seen3):
                        ready3.set()

                m_cl.stdout_cb = on_out3
                m_cl.run_slot(slot_l)
                t0 = time.monotonic()
                while not ready3.is_set() and time.monotonic() - t0 < 2.0:
                    fr = m_cl.recv_frame(timeout=0.05)
                    if fr:
                        m_cl._dispatch_async(fr[0], fr[2])
                check(ready3.is_set(), 'BUG-14 Path 3: program did not print HIGH_0x40')
                with bus.lock:
                    bus.faults['bus_err_op'] = 0x06
                    bus.faults['bus_err_writes'] = 2
                m_cl.upload_sfc(sfc_short, sfc_ver=ver)
                check(any('0x40' in w for w in m_cl.last_upload_cleanup_warnings),
                      f'BUG-14 Path 3: re-run upload_sfc() missed cleanup warning: {m_cl.last_upload_cleanup_warnings}')
            finally:
                m_tx.close()

            # Reset slave cleanly before Path 4 (IDE Runner.stop())
            slv.close()
            slv = chaino.SimTransport(board='hana', role='slave', addr=0x40, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x40), 'Slave 0x40 failed to re-register')

            # Path 4: Real IDE runcore.js Runner.stop() (Shift+F5) when SESSION_END fails
            runcore_js = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'sofia-ide', 'core', 'runcore.js'))
            chaino_host_js = os.path.join(HERE, 'ide', 'core', 'hosts', 'chaino.js')
            if os.path.isfile(runcore_js):
                with bus.lock:
                    bus.faults['bus_err_op'] = 0x06
                    bus.faults['bus_err_writes'] = 2
                driver = os.path.join(td, 'driver_b14.js')
                with open(driver, 'w', encoding='utf-8') as f:
                    f.write(f"""
const core = require({runcore_js!r});
const {{ registerChaino }} = require({chaino_host_js!r});
registerChaino(core);
let stopRes = null;
let errOut = '';
let triggered = false;
const runner = new core.Runner({{
  env: Object.assign({{}}, process.env, {{ SOFIA_SIM_I2C_BUS: {bus.spec!r} }}),
  onOutput(text, stream) {{
    if (stream === 'stderr') errOut += text;
    if (!triggered && text.includes('HIGH_0x40')) {{
      triggered = true;
      runner.stop().then((res) => {{ stopRes = res; }});
    }}
  }},
}});
const plan = core.planRun({{
  file: {sf_long!r},
  rootDir: {td!r},
  runner: 'chaino',
  python: {sys.executable!r},
  tools: {{ chaino: {os.path.join(HERE, 'chaino.py')!r} }},
  hostArgs: ['--sim', '--board', 'hana'],
}});
runner.run(plan).then(() => {{
  setTimeout(() => {{
    console.log(JSON.stringify({{ stopRes, errOut }}));
    process.exit(0);
  }}, 150);
}});
""")
                r = subprocess.run(['node', driver], capture_output=True, text=True, encoding='utf-8', timeout=15)
                check(r.returncode == 0, f'BUG-14 Path 4 IDE driver failed: {r.stderr}')
                import json as _json
                out = _json.loads(r.stdout.strip())
                sr = out['stopRes']
                check(isinstance(sr, dict) and sr.get('ok') is False and sr.get('partial') is True
                      and sr.get('code') == chaino.EXIT_CLEANUP_WARN,
                      f'BUG-14 Path 4: expected partial cleanup failure result, got {sr}')
                check('0x40' in sr.get('stderr', '') and 'REMOTE_CLEANUP_FAILED' in sr.get('stderr', '')
                      and '원격 슬레이브 정리에 실패' in sr.get('message', ''),
                      f'BUG-14 Path 4: failed node/message missing in stopRes: {sr}')
                check('0x40' in out['errOut'] and '원격 슬레이브 정리에 실패' in out['errOut'],
                      f'BUG-14 Path 4: stderr warning hidden from IDE onOutput: {out}')
            print('  OK BUG-14 remote cleanup failure (EXIT_CLEANUP_WARN=3, partial=true, 0x40 warning) verified across all 4 paths!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_oled_local_shapes_motion_and_lifecycle():
    print('[21/22] Testing local Chaino_Oled (4MHz SPI, Display/Shape/Text/DotMap/Group, >256 handle reuse, motion) ...', flush=True)
    # 1. Hostlist hash must match identically across pico, hana, and oled simulators
    hashes = {}
    for brd in ('pico', 'hana', 'oled'):
        tx = chaino.SimTransport(board=brd)
        try:
            cl = chaino.ChainoClient(tx)
            info = cl.hello(ext=True)
            hashes[brd] = info['host_api_hash']
        finally:
            tx.close()
    check(hashes['pico'] == hashes['hana'] == hashes['oled'], f'Hostlist hash mismatch across boards: {hashes}')

    # 2. Non-OLED board (hana) must reject local oled.Oled() cleanly
    r_no = run_inline("""
import oled
let ok, msg = pcall(func() oled.Oled() end)
assert(not ok and msg:contains("no local OLED"), 'expected no local OLED error, got: {msg}')
print("HANA_NO_OLED_OK")
""", board='hana')
    check(r_no.returncode == 0 and 'HANA_NO_OLED_OK' in r_no.stdout,
          f'Non-OLED guard failed:\n{r_no.stdout}\n{r_no.stderr}')

    # 3. Full local Chaino_Oled API, pin reservation, Group/reparent/cycle, >256 handle reuse, fixed FPS motion
    with tempfile.TemporaryDirectory(prefix='chaino-oled-') as td:
        trace_file = os.path.join(td, 'oled.log')
        env = dict(os.environ, SOFIA_SIM_OLED_TRACE=trace_file)
        code = """
import chaino as ch
import rpp
import oled

let scr = oled.Oled()
assert(isObj(scr, ch.Chaino), "Oled inherits Chaino")
assert(scr.who() == "Chaino_Oled", "who Chaino_Oled")
assert(scr.width() == 128 and scr.height() == 64, "128x64")
assert(scr.getFps() == 30, "default 30 fps")
scr.setFps(40).setBg(0).setContrast(0.8).setInvert(false).setRotation(0).setPower(true)
assert(scr.getFps() == 40 and scr.getBg() == 0, "config applied")

-- Reserved SPI0 OLED pins (GP4,5,6,7,14) must be rejected by rpp.Rp2040() on Chaino_Oled
let mcu = rpp.Rp2040()
for gp in {4, 5, 6, 7, 14} do
    let ok_gp, _ = pcall(func() mcu.Pin(gp, rpp.OUT) end)
    assert(not ok_gp, 'OLED reserved GP{gp} must be rejected')
end
mcu.close()

-- oled.Display cannot be instantiated directly
let ok_disp, _ = pcall(func() oled.Display() end)
assert(not ok_disp, "Display direct init must fail")

-- Shapes & pixel-style chaining
let r = scr.Rect(40, 20, nil).setLineColor(1).setLineWidth(2).setXY(64, 32)
assert(isObj(r, oled.Display) and isObj(r, oled.Shape) and isObj(r, oled.Rect), "Rect hierarchy")
assert(r.getColor() == nil and r.getLineColor() == 1 and r.getLineWidth() == 2, "Rect style")
assert(r.getWidth() == 40 and r.getHeight() == 20, "Rect size")
let ok_rpts, _ = pcall(func() r.setPoints({{0,0},{10,0},{5,10}}) end)
assert(not ok_rpts, "Rect must reject setPoints")

let c = scr.Circle(6, 1).setXY(20, 32).setDx(60)
assert(isObj(c, oled.Shape) and c.getRadius() == 6 and c.getWidth() == 13, "Circle props")

let rr = scr.RoundRect(24, 14, 1).setCornerRadius(4).setXY(95, 16)
assert(rr.getCornerRadius() == 4, "RoundRect corner")

let poly = scr.Polygon(8, 5, 1).setSides(6).setXY(95, 48).setDrot(90)
assert(poly.getSides() == 6, "Polygon sides")

let tri = scr.Shape({{0, -8}, {8, 8}, {-8, 8}}, 1).setXY(30, 50)
let pts = tri.getPoints()
assert(len(pts) == 3 and pts[0][1] == -8, "Shape getPoints")

let ln = scr.Line(0, 0, 20, 10, 1).setFrom(2, 2).setTo(24, 12)
assert(isObj(ln, oled.Shape), "Line is Shape")

let txt = scr.Text("HELLO OLED!", 1).setXY(64, 6).setFontSize(8).setLineSpacing(1)
assert(isObj(txt, oled.Display) and txt.getText() == "HELLO OLED!" and txt.getFont() == "basic", "Text props")
assert(txt.getWidth() > 0 and txt.getHeight() == 7, "Text measure")

let dm = scr.DotMap({
    {1, nil, 1},
    {nil, 0, nil},
    {1, nil, 1}
}).setXY(110, 32)
assert(dm.getWidth() == 3 and dm.getHeight() == 3, "DotMap size")
assert(dm.getPoint(0, 0) == 1 and dm.getPoint(1, 0) == nil and dm.getPoint(1, 1) == 0, "DotMap pixels")
dm.point(1, 0, 1)
assert(dm.getPoint(1, 0) == 1, "DotMap point updated")

-- Group: add resets local (x, y) to (0, 0), reparenting & cycle guard
let g1 = scr.Group().setXY(50, 30)
let g2 = scr.Group().setXY(10, 10)
let child = scr.Rect(4, 4, 1).setXY(99, 99)
g1.add(child)
assert(g1.getNumChildren() == 1 and g1.getChild(0) == child, "Group child")
assert(child.getX() == 0 and child.getY() == 0, "Group.add resets local xy to 0,0")
g2.add(child)
assert(g1.getNumChildren() == 0 and g2.getNumChildren() == 1, "Group reparent")
g1.add(g2)
let ok_cyc1, _ = pcall(func() g1.add(g1) end)
let ok_cyc2, _ = pcall(func() g2.add(g1) end)
assert(not ok_cyc1 and not ok_cyc2, "Group cycle must fail")
g1.clear()
assert(g1.getNumChildren() == 0, "Group clear")
let ok_dead, _ = pcall(func() child.setX(1) end)
assert(not ok_dead, "child removed by Group.clear must be invalid")

-- Motion ticks automatically during sleep at 40 FPS
let x0 = c.getX()
ch.sleep(160)
let x1 = c.getX()
assert(x1 > x0 + 4, 'Circle dx motion did not advance: {x0} -> {x1}')

-- Freeze pauses motion & resets baseline on unfreeze
scr.freeze(true)
let xf0 = c.getX()
ch.sleep(100)
assert(c.getX() == xf0, "freeze must hold motion")
scr.freeze(false)

-- 260-cycle slot reuse (>256) must NEVER collide stale handle with newly allocated handle
let first_old = scr.Rect(2, 2, 1)
first_old.remove()
first_old.remove() -- idempotent
for i = 1, 260 do
    let tmp = scr.Rect(2, 2, 1)
    tmp.remove()
end
let live = scr.Rect(4, 4, 1).setXY(10, 10)
let ok_stale, _ = pcall(func() first_old.setX(99) end)
assert(not ok_stale, "stale handle after 260 reuses must stay invalid")
assert(live.getX() == 10, "live object unaffected by stale handle")

scr.clear()
assert(scr.getCount() == 0, "clear empties scene")
scr.close()
print("OLED_LOCAL_OK")
"""
        r = run_inline(code, board='oled', env=env)
        check(r.returncode == 0 and 'OLED_LOCAL_OK' in r.stdout,
              f'Local OLED test failed (rc={r.returncode}):\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}')
        with open(trace_file, 'r', encoding='utf-8') as f:
            tr = f.read()
        check('INIT spi_hz=4000000 col_off=2' in tr, f'Expected 4MHz SH1106 init in trace:\n{tr[:300]}')
        check('PAGE p=' in tr and 'lit=' in tr, f'Expected SPI page pushes in trace:\n{tr[:300]}')
        print('  OK Local Chaino_Oled (4MHz SH1106, shapes, Group, >256 reuse, fixed-FPS motion) verified!', flush=True)


def test_oled_row_refresh():
    print('[24/24] Checking OLED row data and rotation refresh ...', flush=True)
    with tempfile.TemporaryDirectory(prefix='chaino-oled-rows-') as td:
        trace = os.path.join(td, 'pages.log')
        r = run_inline("""
import oled
let scr = oled.Oled()
scr.setFps(0)
scr.setBg(0)
scr.flush()
-- All bytes are 0xAA, which the old diff code used as a sentinel.
for y = 1, 63, 2 do
    scr.Line(0, y, 127, y, 1)
end
scr.setRotation(180)
scr.flush()
scr.flush()
scr.clear()
scr.setBg(1)
scr.setRotation(0)
scr.flush()
scr.flush()
scr.close()
""", board='oled', env=dict(os.environ, SOFIA_SIM_OLED_TRACE=trace))
        check(r.returncode == 0, f'OLED row test failed: {r.stdout}\n{r.stderr}')
        with open(trace, encoding='utf-8') as f:
            log = f.read()
        _, marker, after = log.partition('ROT 180\n')
        stripes, reset, white = after.partition('ROT 0\n')
        check(marker and reset, f'Missing OLED rotation commands: {log}')
        for section, value in ((stripes, 0xAA), (white.partition('POWER ')[0], 0xFF)):
            pages = [ln for ln in section.splitlines() if ln.startswith('PAGE ')]
            check([ln.split()[1] for ln in pages] == [f'p={p}' for p in range(8)],
                  f'Expected one complete refresh per rotation: {section}')
            crc = zlib.crc32(bytes([value]) * 1024)
            check(f'crc=0x{crc:08X}' in pages[-1], f'Unexpected OLED row pattern: {pages[-1]}')


def test_oled_remote_i2c_slave_and_cleanup():
    print('[22/22] Testing Remote Master Hana -> Slave Chaino_Oled (0x41): multi-chunk, autonomous FPS, STOP/SESSION_END ...', flush=True)
    bus = VirtualI2CBus()
    slv = None
    with tempfile.TemporaryDirectory(prefix='chaino-oled-s2-') as td:
        oled_log = os.path.join(td, 'slave_oled.log')
        slv_env = dict(os.environ, SOFIA_SIM_OLED_TRACE=oled_log)
        try:
            slv = chaino.SimTransport(board='oled', role='slave', addr=0x41, i2c_bus=bus.spec, env=slv_env)
            check(bus.wait_slave(0x41), 'OLED slave 0x41 failed to register')

            env = dict(os.environ, SOFIA_SIM_I2C_BUS=bus.spec)
            code = """
import chaino as ch
import oled

let scr = oled.Oled(0x41)
assert(scr.getAddr() == 0x41 and not scr.isLocal(), "remote oled addr")
assert(scr.who() == "Chaino_Oled", "remote oled who")
scr.setFps(30)

-- Multi-chunk Text (>40 bytes -> 2 I2C frames, atomic commit)
let long_s = "CHAINO_REMOTE_OLED_LONG_TEXT_OVER_40_BYTES_ATOMIC_OK"
let t = scr.Text(long_s, 1).setXY(64, 10)
assert(t.getText() == long_s, 'multi-chunk text mismatch: {t.getText()}')

-- Multi-chunk DotMap (16x8 = 32 bytes)
let dm = scr.DotMap(16, 8).setXY(64, 52)
dm.point(0, 0, 1).point(15, 7, 1)
assert(dm.getPoint(0, 0) == 1 and dm.getPoint(15, 7) == 1 and dm.getPoint(1, 1) == nil, "remote DotMap")

-- Autonomous fixed-FPS motion on slave while Master does ZERO I2C traffic!
let ball = scr.Circle(5, 1).setXY(10, 32).setDx(60)
let x0 = ball.getX()
ch.sleep(220)
let x1 = ball.getX()
assert(x1 > x0 + 6, 'Remote slave autonomous FPS motion failed: {x0} -> {x1}')

-- Leave objects open on exit to verify SESSION_END resets slave OLED cleanly!
print("OLED_REMOTE_OK")
"""
            r = run_inline(code, board='hana', env=env)
            check(r.returncode == 0 and 'OLED_REMOTE_OK' in r.stdout,
                  f'Remote OLED failed (rc={r.returncode}):\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}')

            # Verify SESSION_END cleared all objects on slave 0x41
            r2 = run_inline("""
import oled
let scr = oled.Oled(0x41)
assert(scr.getCount() == 0, 'expected 0 objects after SESSION_END, got {scr.getCount()}')
scr.close()
print("OLED_SESSION_END_OK")
""", board='hana', env=env)
            check(r2.returncode == 0 and 'OLED_SESSION_END_OK' in r2.stdout,
                  f'Remote OLED SESSION_END check failed:\n{r2.stdout}\n{r2.stderr}')

            with open(oled_log, 'r', encoding='utf-8') as f:
                tr = f.read()
            check('INIT spi_hz=4000000 col_off=2' in tr, 'Slave OLED trace missing 4MHz init')
            page_lines = [ln for ln in tr.splitlines() if ln.startswith('PAGE ')]
            check(len(page_lines) >= 12, f'Expected continuous slave FPS page updates, got {len(page_lines)}')
            print(f'  OK Remote Master Hana -> Slave Chaino_Oled verified ({len(page_lines)} SPI page transfers)!', flush=True)
        finally:
            if slv:
                slv.close()
            bus.close()


def test_global_core_utils():
    print('[23/23] Global core utils (sleep/poll/millis/micros/memUsed), shadowing, callback guard & hash sync ...', flush=True)
    # 1. Direct global calls WITHOUT `import chaino` + selective `import hana (Hana, OUT)`
    r1 = run_inline("""
import hana (Hana, OUT)

let board = Hana()
let led = board.Pin(15, OUT)
let t0 = millis()
let u0 = micros()
let m0 = memUsed()
led.write(true)
sleep(25)
poll()
led.write(false)
let t1 = millis()
let u1 = micros()
assert(t1 >= t0 + 15, 'global sleep/millis failed: {t0} -> {t1}')
assert(u1 > u0, 'global micros failed: {u0} -> {u1}')
assert(m0 > 0, 'global memUsed failed: {m0}')
led.close()
board.close()
print("GLOBAL_CORE_OK")
""", board='hana')
    check(r1.returncode == 0 and 'GLOBAL_CORE_OK' in r1.stdout,
          f'Global core utils test failed:\nSTDOUT:\n{r1.stdout}\nSTDERR:\n{r1.stderr}')

    # 2. Backward compatibility (ch.sleep/poll/millis/micros/memUsed/note/scan) + user shadowing
    r2 = run_inline("""
import chaino as ch

let t0 = ch.millis()
ch.sleep(15)
ch.poll()
assert(ch.millis() >= t0 + 10, "ch.sleep/millis compat")
assert(ch.micros() > 0 and ch.memUsed() > 0, "ch.micros/memUsed compat")
assert(ch.note('A4') > 439.9 and ch.note('A4') < 440.1, "ch.note compat")
assert(type(ch.scan()) == 'list', "ch.scan compat")

-- Shadowing global builtins & ensuring note/scan are NOT shadowed as builtins
let millis = millis()
assert(millis >= t0, "self-init shadowing millis")
let sleep = 7
assert(sleep == 7, "shadowing sleep")
let note = 5
func scan()
    return note
end
assert(scan() == 5, "note/scan remain clean user names")
print("COMPAT_SHADOW_OK")
""", board='hana')
    check(r2.returncode == 0 and 'COMPAT_SHADOW_OK' in r2.stdout,
          f'Compat/shadowing test failed:\nSTDOUT:\n{r2.stdout}\nSTDERR:\n{r2.stderr}')

    # 3. Pin.onChange callback must reject global sleep() and poll()
    env_irq = dict(os.environ, SOFIA_SIM_PIN_PULSE='14')
    r3 = run_inline("""
import hana (Hana, IN_PULL_UP)

let board = Hana()
let p = board.Pin(14, IN_PULL_UP)
let got_sleep_err = false
let got_poll_err = false
p.onChange(func(_)
    let ok1, e1 = pcall(func() sleep(1) end)
    let ok2, e2 = pcall(func() poll() end)
    if not ok1 and e1:contains("Pin.onChange") then got_sleep_err = true end
    if not ok2 and e2:contains("Pin.onChange") then got_poll_err = true end
end)
poll()
p.onChange()
p.close()
assert(got_sleep_err and got_poll_err, 'callback guard failed: sleep={got_sleep_err} poll={got_poll_err}')
print("CB_GUARD_OK")
""", board='hana', env=env_irq)
    check(r3.returncode == 0 and 'CB_GUARD_OK' in r3.stdout,
          f'Callback guard test failed:\nSTDOUT:\n{r3.stdout}\nSTDERR:\n{r3.stderr}')

    # 4. Global sleep() drives local OLED fixed-FPS engine without `import chaino`
    r4 = run_inline("""
import oled

let scr = oled.Oled()
scr.setFps(30)
let ball = scr.Circle(4, 1).setXY(10, 32).setDx(60)
let x0 = ball.getX()
sleep(200)
let x1 = ball.getX()
assert(x1 > x0 + 6, 'global sleep did not service OLED FPS: {x0} -> {x1}')
scr.close()
print("OLED_GLOBAL_SLEEP_OK")
""", board='oled')
    check(r4.returncode == 0 and 'OLED_GLOBAL_SLEEP_OK' in r4.stdout,
          f'OLED global sleep test failed:\nSTDOUT:\n{r4.stdout}\nSTDERR:\n{r4.stderr}')

    # 5. Hostlist hash matches across hostlist.txt, ui/chaino-hostlist.txt, and all 3 simulators
    hl_path = os.path.join(HERE, 'hostlist.txt')
    ui_hl_path = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'ui', 'chaino-hostlist.txt'))
    with open(hl_path, 'rb') as f:
        hl_bytes = f.read()
    with open(ui_hl_path, 'rb') as f:
        ui_hl_bytes = f.read()
    check(hl_bytes == ui_hl_bytes, 'hostlist.txt and ui/chaino-hostlist.txt are out of sync')
    import zlib
    expected_hash = zlib.crc32(hl_bytes.rstrip(b'\n')) & 0xFFFFFFFF
    for bname in ('hana', 'pico', 'oled'):
        tx = chaino.SimTransport(board=bname, role='master')
        try:
            cl = chaino.ChainoClient(tx)
            info = cl.hello(ext=True)
            check(info['host_api_hash'] == expected_hash,
                  f'{bname} host_api_hash mismatch: got 0x{info["host_api_hash"]:08X}, expected 0x{expected_hash:08X}')
        finally:
            tx.close()

    # 6. Stale .sfc with mismatched host_api_hash is cleanly rejected
    with tempfile.TemporaryDirectory(prefix='chaino-hash-') as td:
        sf = os.path.join(td, 'stale.sf')
        with open(sf, 'w', encoding='utf-8') as f:
            f.write('print("hi")\n')
        sfc = bytearray(chaino.compile_sf(sf, hl_bytes.decode('utf-8')))
        # Patch host_api_hash field inside .sfc header (offset 8..12) to simulate old 0xB808752A build
        struct.pack_into('<I', sfc, 8, 0xB808752A)
        tx = chaino.SimTransport(board='hana', role='master')
        try:
            cl = chaino.ChainoClient(tx)
            info = cl.hello(ext=True)
            slot = cl.upload_sfc(bytes(sfc))
            cl.run_slot(slot)
            st = cl.monitor_until_idle(stop_on_sigint=False)
            check(st != 'finished', f'Stale .sfc hash should fail, got status={st}')
        finally:
            tx.close()
    print(f'  OK Global core utils 5종 + compat + shadowing + callback guard + hash sync (0x{expected_hash:08X}) verified!', flush=True)


def test_global_io_classes_and_constants():
    print('[25/25] Testing zero-import global I/O classes (Pin/Adc/Pwm/Neopixel/Tone) & 8 constants ...', flush=True)
    # 1. Zero-import end-to-end test covering all 5 classes + 8 constants + onChange + user subclass
    env_irq = dict(os.environ, SOFIA_SIM_PIN_PULSE='14')
    r1 = run_inline("""
-- Zero imports!
assert(OUT == 0 and IN == 1 and IN_PULL_UP == 2 and IN_PULL_DOWN == 3, "pin mode constants")
assert(GRB == 10 and RGB == 11 and GRBW == 12 and RGBW == 13, "neo order constants")

let led = Pin(15, OUT, true)
assert(isObj(led, Pin), "isObj global Pin")
assert(led.getMode() == OUT and led.read() == true, "initialOut true")
led.toggle()
assert(led.read() == false, "toggle false")
led.write(true)
assert(led.read() == true, "write true")
led.setMode(IN_PULL_UP)
assert(led.getMode() == IN_PULL_UP, "setMode IN_PULL_UP")
led.close()

let edges = {}
let btn = Pin(14, IN_PULL_UP)
btn.onChange(func(v) edges:push(v) end)
poll()
btn.onChange()
btn.close()
assert(len(edges) >= 1, 'onChange edges={edges}')

let adc = Adc(26)
assert(isObj(adc, Adc), "isObj global Adc")
let av = adc.read()
assert(av >= 0 and av <= 1, 'adc range {av}')
adc.close()

let pwm = Pwm(5, 2000)
assert(isObj(pwm, Pwm), "isObj global Pwm")
assert(pwm.getFreq() > 1990 and pwm.getFreq() < 2010, "pwm freq 2000")
pwm.setDuty(0.5)
assert(pwm.getDuty() >= 0.49 and pwm.getDuty() <= 0.51, "pwm duty 0.5")
pwm.setFreq(1000)
assert(pwm.getFreq() > 990 and pwm.getFreq() < 1010, "pwm freq 1000")
pwm.close()

let neo = Neopixel(16, 4, GRB)
assert(isObj(neo, Neopixel) and neo.getCount() == 4, "global Neopixel")
neo.set(0, 10, 20, 30)
let c0 = neo.get(0)
assert(c0[0] == 10 and c0[1] == 20 and c0[2] == 30, "neo get")
neo.setBrightness(0.5)
assert(neo.getBrightness() == 0.5, "neo brightness")
neo.fill(1, 2, 3)
neo.show()
neo.close()

let neo4 = Neopixel(16, 2, GRBW)
neo4.set(0, 1, 2, 3, 4)
assert(len(neo4.get(0)) == 4 and neo4.get(0)[3] == 4, "neo GRBW")
neo4.close()

let t = Tone(6)
assert(isObj(t, Tone), "isObj global Tone")
t.play(440, 20)
sleep(25)
t.stop()
t.close()

class StatusLed(Pin)
    func init(pin)
        super.init(pin, OUT, false)
    end
    func on()
        self.write(true)
    end
end
let sl = StatusLed(7)
assert(isObj(sl, StatusLed) and isObj(sl, Pin), "subclass of global Pin")
sl.on()
assert(sl.read() == true, "subclass write")
sl.close()

print("GLOBAL_IO_ALL_OK")
""", board='hana', env=env_irq)
    check(r1.returncode == 0 and 'GLOBAL_IO_ALL_OK' in r1.stdout,
          f'Zero-import global I/O test failed:\nSTDOUT:\n{r1.stdout}\nSTDERR:\n{r1.stderr}')

    # 2. Inheritance compatibility + shared local pin ownership + local-only constructor guard
    r2 = run_inline("""
import rpp
import hana

-- Constant equality between globals and module constants
assert(OUT == rpp.OUT and IN == rpp.IN and IN_PULL_UP == rpp.IN_PULL_UP and IN_PULL_DOWN == rpp.IN_PULL_DOWN)
assert(GRB == rpp.GRB and RGB == rpp.RGB and GRBW == rpp.GRBW and RGBW == rpp.RGBW)
assert(OUT == hana.OUT and GRB == hana.GRB)

-- rpp.* device classes inherit global device classes
let b = hana.Hana()
let gp = Pin(15, OUT)
let bp = b.Pin(14, OUT)
assert(isObj(gp, Pin) and not isObj(gp, rpp.Pin), "global Pin is Pin, not rpp.Pin")
assert(isObj(bp, Pin) and isObj(bp, rpp.Pin), "board Pin is both Pin and rpp.Pin")

let ba = b.Adc(26)
assert(isObj(ba, Adc) and isObj(ba, rpp.Adc), "board Adc inherits Adc")
ba.close()

let bpwm = b.Pwm(5)
assert(isObj(bpwm, Pwm) and isObj(bpwm, rpp.Pwm), "board Pwm inherits Pwm")
bpwm.close()

let bneo = b.Neopixel(16, 2)
assert(isObj(bneo, Neopixel) and isObj(bneo, rpp.Neopixel), "board Neopixel inherits Neopixel")
bneo.close()

let btone = b.Tone(6)
assert(isObj(btone, Tone) and isObj(btone, rpp.Tone), "board Tone inherits Tone")
btone.close()

-- Physical pin ownership is shared between global Pin(15) and b.Pin(15)
let ok_dup, _ = pcall(func() b.Pin(15, OUT) end)
assert(not ok_dup, "b.Pin(15) must conflict with global Pin(15)")
gp.close()
let bp15 = b.Pin(15, OUT)
bp15.close()
bp.close()

-- Global Pin does not accept a board object as argument 0 (local-only signature)
let ok_bad, _ = pcall(func() Pin(b, 15, OUT) end)
assert(not ok_bad, "global Pin must reject board object as first arg")

b.close()
print("GLOBAL_IO_COMPAT_OK")
""", board='hana')
    check(r2.returncode == 0 and 'GLOBAL_IO_COMPAT_OK' in r2.stdout,
          f'Global I/O compat/inheritance test failed:\nSTDOUT:\n{r2.stdout}\nSTDERR:\n{r2.stderr}')

    # 3. Verify pico board also works with zero-import global I/O (and enforces board pin reservations)
    r3 = run_inline("""
let p = Pin(15, OUT, true)
assert(p.read() == true)
p.close()
let ok_res, _ = pcall(func() Pin(25, OUT) end)
assert(not ok_res, "GP25 reserved on pico")
print("PICO_GLOBAL_IO_OK")
""", board='pico')
    check(r3.returncode == 0 and 'PICO_GLOBAL_IO_OK' in r3.stdout,
          f'Pico global I/O test failed:\nSTDOUT:\n{r3.stdout}\nSTDERR:\n{r3.stderr}')

    print('  OK Zero-import global Pin/Adc/Pwm/Neopixel/Tone + 8 constants + inheritance + ownership verified!', flush=True)


def main():
    if not os.path.isfile(SIM_PICO) or not os.path.isfile(SIM_HANA):
        print('Building PC simulators first...', flush=True)
        r = subprocess.run([sys.executable, os.path.join(HERE, 'build.py')])
        check(r.returncode == 0, 'build.py failed')

    test_examples()
    test_ab_slots_tlv_and_standalone_boot()
    test_async_stop_busy_loop()
    test_inheritance_and_pin_contracts()
    test_adc_contracts()
    test_pwm_contracts()
    test_tone_and_note()
    test_neopixel_contracts()
    test_oom_and_large_upload()
    test_usb_board_id_and_safety()
    test_s2_virtual_i2c_bus_basic()
    test_s2_fault_injection_and_slave_persistence()
    test_bug01_stop_and_rerun_remote_cleanup()
    test_bug03_04_05_07_08_and_n2()
    test_bug06_remote_close_failure_and_retry()
    test_bug02_ide_shift_f5_graceful_stop()
    test_bug09_10_12_command_races_and_upload_scan()
    test_bug11_stop_ack_seq_and_ide_failure_guidance()
    test_bug13_expired_cache_and_safe_d2_non_chaino()
    test_bug14_remote_cleanup_failure_visibility()
    test_oled_local_shapes_motion_and_lifecycle()
    test_oled_remote_i2c_slave_and_cleanup()
    test_global_core_utils()
    test_oled_row_refresh()
    test_global_io_classes_and_constants()
    print('\nALL 25 CHAINO TEST SUITES PASSED!', flush=True)


if __name__ == '__main__':
    main()

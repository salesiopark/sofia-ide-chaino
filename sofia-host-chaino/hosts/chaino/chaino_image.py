"""RP2040 Chaino module region. Keep in sync with firmware/rp_module.inc."""
from pathlib import Path
import json
import struct
import zlib

MODULE_OFFSET = 0x140000
CONFIG_OFFSET = 0x17e000
XIP = 0x10000000
MAGIC = (0x0A324655, 0x9E5D5157, 0x2000)
RP2040 = 0xE48BFF56
END = 0x0AB16F30


def pages(uf2):
    result = {}
    if not uf2 or len(uf2) % 512:
        raise ValueError('invalid UF2 length')
    for i in range(0, len(uf2), 512):
        a, b, flags, addr, size, index, count, family = struct.unpack_from('<8I', uf2, i)
        if ((a, b, flags) != MAGIC or family != RP2040 or size != 256 or
                count != len(uf2)//512 or index != i//512 or
                struct.unpack_from('<I', uf2, i+508)[0] != END):
            raise ValueError('invalid RP2040 UF2 block')
        offset = addr - XIP
        if offset < 0 or offset >= CONFIG_OFFSET or offset % 256 or offset in result:
            raise ValueError('UF2 block outside firmware/module region or overlapping')
        result[offset] = uf2[i+32:i+288]
    return result


def combine(uf2, image):
    base = pages(uf2)
    base.pop(MODULE_OFFSET, None)  # base firmware includes an explicit erase marker
    if min(base) != 0 or max(base) >= MODULE_OFFSET or MODULE_OFFSET + len(image) > CONFIG_OFFSET:
        raise ValueError('firmware and module regions overlap')
    for i in range(0, len(image), 256):
        base[MODULE_OFFSET+i] = image[i:i+256].ljust(256, b'\xff')
    blocks = bytearray()
    for index, (offset, data) in enumerate(sorted(base.items())):
        blocks += struct.pack('<8I', *MAGIC, XIP+offset, 256, index, len(base), RP2040)
        blocks += data + bytes(220) + struct.pack('<I', END)
    return bytes(blocks)


def package(project, board, api, sfc):
    raw = json.dumps(api, separators=(',', ':'), sort_keys=True).encode()
    if len(raw) > 512 or len(sfc) > 80*1024:
        raise ValueError('module exceeds 512-byte API or 80 KiB program limit')
    host_hash, = struct.unpack_from('<I', sfc, 8)
    header = struct.pack('<8s6I16s', b'CHMOD001', len(sfc), zlib.crc32(sfc), api['hash'],
                         host_hash, len(raw), zlib.crc32(raw), board.encode())
    header += struct.pack('<I', zlib.crc32(header))
    image = header.ljust(256, b'\xff') + sfc + raw
    firmware = Path(__file__).parent / 'build' / f'sofia-chaino-{board}.uf2'
    uf2 = firmware.read_bytes()
    if b'CHMOD001' not in uf2 and b'CHMOD001' not in b''.join(pages(uf2).values()):
        raise ValueError('base firmware does not support modules')
    result = combine(uf2, image)
    out = project / 'build'
    out.mkdir(exist_ok=True)
    name = api['name'].lower()
    output = out / f'chaino-{name}.uf2'
    (out / 'init.sfc').write_bytes(sfc)
    (out / f'{name}.api').write_bytes(raw)
    output.write_bytes(result)
    print(output)


def simulator_flash(uf2):
    flash = bytearray(b'\xff' * (2*1024*1024))
    for offset, data in pages(uf2).items():
        flash[offset:offset+256] = data
    return flash

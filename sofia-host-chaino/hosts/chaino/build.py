"""Build Chaino RP2040 host PC tools (hostlist_gen, sim_chaino, sim_chaino_hana),
generate hostlist.txt, and optionally build real RP2040 .uf2 firmware via Pico SDK CMake.

Usage:
    python build.py                      # build hostlist_gen + sim_chaino + sim_chaino_hana + hostlist.txt
    python build.py --uf2                # also build build/sofia-chaino-hana.uf2
    python build.py --uf2 --board pico   # build build/sofia-chaino-pico.uf2
    python build.py --uf2 --board all    # build both hana and pico UF2 files
"""
import glob
import os
import shutil
import subprocess
import sys
from chaino_image import MODULE_OFFSET, combine

HERE = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.join(HERE, 'firmware')
BUILD_DIR = os.path.join(HERE, 'build')


def _find_sofia_2c():
    env = os.environ.get('SOFIA_SCRIPT_DIR')
    if env:
        return os.path.abspath(os.path.join(env, '2-c'))
    d = HERE
    for _ in range(6):
        d = os.path.dirname(d)
        for cand in (os.path.join(d, 'sofia-script', '2-c'), os.path.join(d, '2-c')):
            if os.path.isfile(os.path.join(cand, 'include', 'sofia.h')):
                return os.path.abspath(cand)
    sys.exit('build.py: sofia-script/2-c not found (set SOFIA_SCRIPT_DIR or place sofia-script beside this repository)')


SOFIA_2C = _find_sofia_2c()
CC = os.environ.get('CC', 'gcc')
EXE = '.exe' if os.name == 'nt' else ''

COMMON_FLAGS = ['-std=c11', '-Wall', '-Wextra', '-O1', '-g',
                f'-I{FW_DIR}', f'-I{os.path.join(SOFIA_2C, "include")}']

MCU_PROFILE_DEFS = [
    '-DSF_NO_OS=1',
    '-DSF_NO_FILE=1',
    '-DSF_NO_JSON=0',
    '-DSF_STOPCHECK=1',
    '-DSF_GC_FIRST=16384',
    '-DSF_MAX_DEPTH=128',
    '-DSF_MAX_CCALLS=32',
    '-DSF_JSON_DEPTH=32',
    '-include', os.path.join(FW_DIR, 'rp_seed.h'),
]

# Config A starts 8 KiB before Slot A (2 MiB - 512 KiB - 8 KiB = 0x17E000)
RP_CFG_A_OFFSET = 2 * 1024 * 1024 - 512 * 1024 - 8 * 1024


def run(cmd, cwd=HERE):
    print('+', ' '.join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd)
    if r.returncode != 0:
        sys.exit(r.returncode)


def build_pc_tools(out_dir=BUILD_DIR, regen_hostlist=True):
    os.makedirs(out_dir, exist_ok=True)
    sofia_src = sorted(glob.glob(os.path.join(SOFIA_2C, 'src', '*.c')))

    if regen_hostlist:
        os.makedirs(BUILD_DIR, exist_ok=True)
        hl_exe = os.path.join(BUILD_DIR, 'hostlist_gen' + EXE)
        run([CC] + COMMON_FLAGS + [
            os.path.join(FW_DIR, 'hostlist_gen.c'),
            os.path.join(FW_DIR, 'rp_crc.c'),
        ] + sofia_src + ['-o', hl_exe, '-lm'])

        hl_txt = os.path.join(HERE, 'hostlist.txt')
        run([hl_exe, hl_txt])

    fw_core = [
        os.path.join(FW_DIR, 'sim_rp2040.c'),
        os.path.join(FW_DIR, 'rp_alloc.c'),
        os.path.join(FW_DIR, 'rp_crc.c'),
        os.path.join(FW_DIR, 'rp_flash.c'),
        os.path.join(FW_DIR, 'rp_proto.c'),
        os.path.join(FW_DIR, 'chaino_dev.c'),
        os.path.join(FW_DIR, 'chaino_oled_engine.c'),
        os.path.join(FW_DIR, 'chaino_proto.c'),
        os.path.join(FW_DIR, 'rp_host.c'),
    ]
    extra_libs = ['-lm', '-lws2_32'] if os.name == 'nt' else ['-lm', '-lpthread']

    # 1. Pico profile simulator
    sim_pico = os.path.join(out_dir, 'sim_chaino' + EXE)
    run([CC] + COMMON_FLAGS + MCU_PROFILE_DEFS + fw_core + sofia_src + ['-o', sim_pico] + extra_libs)

    # 2. Chaino_Hana v1 profile simulator (GP26..29 ADC, GP8 M/S, GP16 NeoPixel, user mask 0x3C01C0F3)
    sim_hana = os.path.join(out_dir, 'sim_chaino_hana' + EXE)
    run([CC] + COMMON_FLAGS + MCU_PROFILE_DEFS + ['-DCH_BOARD_HANA=1'] +
        fw_core + sofia_src + ['-o', sim_hana] + extra_libs)

    # 3. Chaino_Oled v1 profile simulator (1.3" SPI0 SH1106 128x64 OLED, GP4/5/6/7/14 reserved)
    sim_oled = os.path.join(out_dir, 'sim_chaino_oled' + EXE)
    run([CC] + COMMON_FLAGS + MCU_PROFILE_DEFS + ['-DCH_BOARD_OLED=1'] +
        fw_core + sofia_src + ['-o', sim_oled] + extra_libs)

    print(f'Built PC tools: {sim_pico}, {sim_hana}, {sim_oled}', flush=True)


def build_uf2(board='hana'):
    if board == 'all':
        build_uf2('hana')
        build_uf2('pico')
        build_uf2('oled')
        return

    sdk = os.environ.get('PICO_SDK_PATH', '')
    arm_gcc = shutil.which('arm-none-eabi-gcc')
    cmake = shutil.which('cmake')
    if not sdk or not os.path.isdir(sdk):
        print('ERROR: PICO_SDK_PATH is not set or does not exist.', file=sys.stderr)
        sys.exit(2)
    if not arm_gcc:
        print('ERROR: arm-none-eabi-gcc not found in PATH.', file=sys.stderr)
        sys.exit(2)
    if not cmake:
        print('ERROR: cmake not found in PATH.', file=sys.stderr)
        sys.exit(2)

    oled_opt = 'OFF'
    if board == 'hana':
        pico_board = 'waveshare_rp2040_zero'
        hana_opt = 'ON'
    elif board == 'oled':
        pico_board = 'waveshare_rp2040_zero'
        hana_opt = 'OFF'
        oled_opt = 'ON'
    elif board in ('pico', 'pico_w'):
        pico_board = board
        hana_opt = 'OFF'
    else:
        print(f'ERROR: unsupported board profile "{board}" (use hana, oled, pico, pico_w, or all)', file=sys.stderr)
        sys.exit(2)

    uf2_build = os.path.join(BUILD_DIR, f'uf2-{board}')
    os.makedirs(uf2_build, exist_ok=True)
    gen = ['-G', 'Ninja'] if shutil.which('ninja') else []
    run([cmake] + gen + [
        '-S', FW_DIR,
        '-B', uf2_build,
        f'-DPICO_BOARD={pico_board}',
        f'-DCH_BOARD_HANA={hana_opt}',
        f'-DCH_BOARD_OLED={oled_opt}',
        f'-DSOFIA_2C_DIR={SOFIA_2C}',
    ])
    run([cmake, '--build', uf2_build])

    src_uf2 = os.path.join(uf2_build, 'sofia_chaino.uf2')
    dst_uf2 = os.path.join(BUILD_DIR, f'sofia-chaino-{board}.uf2')
    if not os.path.isfile(src_uf2):
        print(f'ERROR: expected UF2 not found at {src_uf2}', file=sys.stderr)
        sys.exit(1)

    src_bin = os.path.join(uf2_build, 'sofia_chaino.bin')
    if os.path.isfile(src_bin):
        bin_sz = os.path.getsize(src_bin)
        print(f'Firmware [{board}] binary size: {bin_sz:,} bytes '
              f'(Config A starts at {RP_CFG_A_OFFSET:,} bytes, margin {RP_CFG_A_OFFSET - bin_sz:,} bytes)',
              flush=True)
        if bin_sz >= MODULE_OFFSET:
            print('ERROR: firmware image overlaps module region (0x140000)!', file=sys.stderr)
            sys.exit(1)

    # Reinstalling stock firmware must disable an older module even if its API still matches.
    with open(src_uf2, 'rb') as src:
        firmware = combine(src.read(), bytes(256))
    with open(dst_uf2, 'wb') as dst:
        dst.write(firmware)
    print(f'Built UF2 firmware: {dst_uf2}', flush=True)


def main(argv):
    do_uf2 = '--uf2' in argv
    board = 'hana'
    if '--board' in argv:
        idx = argv.index('--board')
        if idx + 1 < len(argv):
            board = argv[idx + 1]
    out_dir = None
    if '--out' in argv:
        idx = argv.index('--out')
        if idx + 1 < len(argv):
            out_dir = os.path.abspath(argv[idx + 1])

    if out_dir:
        build_pc_tools(out_dir=out_dir, regen_hostlist=False)
        if do_uf2:
            build_uf2(board=board)
        copied = 0
        for uf2 in sorted(glob.glob(os.path.join(BUILD_DIR, 'sofia-chaino-*.uf2'))):
            shutil.copy2(uf2, os.path.join(out_dir, os.path.basename(uf2)))
            copied += 1
        if copied == 0:
            print('ERROR: no pre-built sofia-chaino-*.uf2 found; run `python build.py --uf2 --board all` first',
                  file=sys.stderr)
            sys.exit(1)
        print(f'Staged release artifacts ({copied} UF2) in {out_dir}', flush=True)
        return

    build_pc_tools()
    if do_uf2:
        build_uf2(board=board)


if __name__ == '__main__':
    main(sys.argv[1:])

"""Build and run the checks of what the runtime does with the player's files while another program holds them:
save_files_check.c (saves, also with the game killed before every change it makes to the disk, and --probe-save),
start_files_check.c (lumen.ini, playtime.txt, LUMEN_* variables, the Mystery Gift switch), overlay_open_check.c (a mod's
file opened during play).

Usage: host_files_check.py   (Linux, clang: gcc does not compile runtime/simd_fp.h; no game files, no libraries)
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'runtime'
CHECKS = {'save_files_check': [], 'start_files_check': ['ov_gift.c'], 'overlay_open_check': []}
# What the sources include and these checks never call: declarations only.
STUBS = {
    'SDL3/SDL_clipboard.h': '#include <stdbool.h>\nbool SDL_SetClipboardText(const char *text);\n',
    'zstd.h': '''#include <stddef.h>
#define ZSTD_CONTENTSIZE_UNKNOWN (0ull - 1)
#define ZSTD_CONTENTSIZE_ERROR (0ull - 2)
typedef struct ZSTD_DCtx ZSTD_DCtx;
typedef struct ZSTD_DDict ZSTD_DDict;
unsigned long long ZSTD_getFrameContentSize(const void *z, size_t n);
size_t ZSTD_compress(void *out, size_t cap, const void *in, size_t n, int level);
size_t ZSTD_compressBound(size_t n);
size_t ZSTD_decompress(void *out, size_t cap, const void *z, size_t n);
size_t ZSTD_decompressDCtx(ZSTD_DCtx *c, void *out, size_t cap, const void *z, size_t n);
size_t ZSTD_decompress_usingDDict(ZSTD_DCtx *c, void *out, size_t cap, const void *z, size_t n, const ZSTD_DDict *d);
unsigned ZSTD_isError(size_t code);
unsigned ZSTD_getDictID_fromFrame(const void *z, size_t n);
unsigned ZSTD_getDictID_fromDDict(const ZSTD_DDict *d);
ZSTD_DCtx *ZSTD_createDCtx(void);
size_t ZSTD_freeDCtx(ZSTD_DCtx *c);
ZSTD_DDict *ZSTD_createDDict(const void *data, size_t n);
size_t ZSTD_freeDDict(ZSTD_DDict *d);
''',
    # a build without a RomFS, as tools/romfs_index.py writes it
    'romfs_config.h': '#define ROMFS_MISSING 1\n#define ROMFS_IMAGE_SIZE 0ull\n#define ROMFS_IMAGE_SHA256 ""\n'
                      '#define ROMFS_INDEX_SHA256 ""\n#define ROMFS_FILE_COUNT 0ull\n',
    # what recomp/gen.py writes for a game, as far as the headers read it; the addresses are made up
    'layout.json': json.dumps([{'name': 'main', 'base': '0x7000000000', 'size': '0x4000'}]),
    'layout.h': '#pragma once\n#define MOD_COUNT 1\n#define MOD_LIST(X) X(main, MAIN)\n'
                '#define MOD_MAIN_BASE 0x7000000000ull\n#define MOD_MAIN_SIZE 0x4000ull\n',
}


def main():
    work = ROOT / 'build' / 'test' / 'host_files'
    for name, text in STUBS.items():
        (work / 'inc' / name).parent.mkdir(parents=True, exist_ok=True)
        (work / 'inc' / name).write_text(text)
    failed = 0
    boot = (RUNTIME / 'boot.c').read_text(encoding='utf-8')
    boot = boot[boot.index('void rt_boot(void)'):]
    if not 0 < boot.find('gift_init();') < boot.find('hostfn_seal();'):
        print('FAIL: rt_boot does not call gift_init before hostfn_seal')
        failed = 1
    for name, more in CHECKS.items():
        run_dir = work / name
        shutil.rmtree(run_dir, ignore_errors=True)
        run_dir.mkdir()
        subprocess.check_call([os.environ.get('CC', 'clang'), '-std=gnu2x', '-g', '-O1', '-Wall',
                               '-Wno-bitwise-instead-of-logical', '-Wno-unused-function',
                               '-ffunction-sections', '-fdata-sections', '-march=x86-64-v3', '-fno-strict-aliasing',
                               '-I', str(work / 'inc'), '-I', str(RUNTIME), str(ROOT / 'tests' / f'{name}.c'),
                               *(str(RUNTIME / f) for f in [*more, 'platform/linux.c', 'platform/common.c']), '-no-pie',
                               '-Wl,--gc-sections,--unresolved-symbols=ignore-all', '-lpthread', '-ldl', '-lm',
                               '-o', str(run_dir / name)])
        env = {k: v for k, v in os.environ.items() if not k.startswith(('LUMEN_', 'TOTK_', 'ZA_', 'SteamDeck'))}
        failed |= subprocess.run([str(run_dir / name)], cwd=run_dir, env=env, timeout=120).returncode != 0
    print('host_files_check: FAILED' if failed else 'host_files_check: passed')
    return int(failed)


if __name__ == '__main__':
    sys.exit(main())

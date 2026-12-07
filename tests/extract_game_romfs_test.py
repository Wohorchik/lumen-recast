"""tools/extract_game_romfs.py and tools/build_hactool.py pure logic on made-up inputs: argument checks, the merge
space margin and the source lists read from Makefile text. No game data, no keys.

Run: python tests/extract_game_romfs_test.py
"""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
import build_hactool  # noqa: E402
import extract_game_romfs as egr  # noqa: E402

TOP = '''include config.mk
hactool$(EXEEXT): save.o sha.o aes.o \\
 main.o $(RESOURCES)
\t$(CC) -o $@ $^
CFLAGS += -D_BSD_SOURCE -D_FILE_OFFSET_BITS=64
aes.o: aes.h types.h
'''
LIB = '''OBJS_CRYPTO=\taes.o\t\taesni.o\t\t\\
\t\tbignum.o
OBJS_X509=\tx509.o
OBJS_TLS=\tdebug.o\t\tssl_tls.o
'''


class Tests(unittest.TestCase):
    def test_source_lists(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d)
            (src / 'mbedtls' / 'library').mkdir(parents=True)
            (src / 'Makefile').write_text(TOP)
            (src / 'mbedtls' / 'library' / 'Makefile').write_text(LIB)
            sources, libs = build_hactool.source_lists(src)
            self.assertEqual(sources, ['save.c', 'sha.c', 'aes.c', 'main.c'])
            self.assertEqual(libs['mbedcrypto'], ['mbedtls/library/aes.c', 'mbedtls/library/aesni.c',
                                                  'mbedtls/library/bignum.c'])
            self.assertEqual(libs['mbedx509'], ['mbedtls/library/x509.c'])
            self.assertEqual(libs['mbedtls'], ['mbedtls/library/debug.c', 'mbedtls/library/ssl_tls.c'])
            self.assertEqual(build_hactool.makefile_defines(src), ['-D_BSD_SOURCE', '-D_FILE_OFFSET_BITS=64'])

    def test_missing_line(self):
        with self.assertRaises(ValueError):
            build_hactool.makefile_objects('all:\n', 'OBJS_TLS=', '=')

    def test_merge_space(self):
        self.assertEqual(egr.merge_extra_space(5 << 30), (5 << 30) + (1 << 30))

    def test_arguments(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            for n in ('base.nsp', 'keys'):
                (d / n).write_bytes(b'')
            common = ['--game', 'za', '--base', str(d / 'base.nsp'), '--keys', str(d / 'keys')]
            with self.assertRaises(SystemExit):   # --update without --hactool
                egr.parse_args(common + ['--update', str(d / 'base.nsp'), '--out', str(d / 'o')])
            with self.assertRaises(SystemExit):   # missing file
                egr.parse_args(['--game', 'za', '--base', str(d / 'no.nsp'), '--keys', str(d / 'keys'),
                                '--out', str(d / 'o')])
            (d / 'full').mkdir()
            (d / 'full' / 'x').write_bytes(b'')
            with self.assertRaises(SystemExit):   # non-empty output
                egr.parse_args(common + ['--out', str(d / 'full')])
            args = egr.parse_args(common + ['--out', str(d / 'o')])
            self.assertIsNone(args.update)


if __name__ == '__main__':
    unittest.main()

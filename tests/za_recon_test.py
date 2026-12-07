"""tools/za_recon.py on made-up inputs: a small NSO with MOD0, dynamic section and dynsym, a minimal main.npdm, and a
runtime directory with HOST_OVERRIDE lines. No game data, no keys, no decryption.

Run: python tests/za_recon_test.py   (needs lz4)
"""
import hashlib
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

import lz4.block

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
import za_recon  # noqa: E402

PAGE = 0x1000


def build_nso(symbols, strings=b'', compress=True):
    """NSO with text (MOD0), rodata (dynstr, dynsym, hash, strings) and data (dynamic) segments of one page each.
    symbols: [(name, defined)]."""
    text = bytearray(PAGE)
    struct.pack_into('<I', text, 4, 0x100)
    mod0 = 0x100
    # MOD0 offsets are relative to the MOD0 address; dynamic is at image 0x2000, the rest point at the data page.
    struct.pack_into('<4s6i', text, mod0, b'MOD0', 0x2000 - mod0, 0x2800 - mod0, 0x2900 - mod0, 0, 0, 0)
    ro = bytearray(PAGE)
    strtab, cursor = bytearray(b'\0'), []
    for name, _ in symbols:
        cursor.append(len(strtab))
        strtab += name.encode() + b'\0'
    ro[0:len(strtab)] = strtab
    symtab = 0x200
    for i, (name, defined) in enumerate(symbols, 1):
        struct.pack_into('<IBBHQQ', ro, symtab + i * 24, cursor[i - 1], 0x12, 0, 1 if defined else 0, 0x1000 if defined else 0, 8)
    hashoff = 0x400
    struct.pack_into('<II', ro, hashoff, 1, len(symbols) + 1)
    ro[0x600:0x600 + len(strings)] = strings
    data = bytearray(PAGE)
    dyn = [(4, 0x1000 + hashoff), (5, 0x1000), (6, 0x1000 + symtab), (10, len(strtab)), (0, 0)]
    for i, (tag, val) in enumerate(dyn):
        struct.pack_into('<QQ', data, i * 16, tag, val)
    segs = [bytes(text), bytes(ro), bytes(data)]
    blobs = [lz4.block.compress(s, store_size=False) if compress else s for s in segs]
    header = bytearray(0x100)
    header[0:4] = b'NSO0'
    flags = 0x7 | 0x38 if compress else 0x38
    struct.pack_into('<I', header, 0xC, flags)
    off = 0x100
    for i, (seg, blob) in enumerate(zip(segs, blobs)):
        struct.pack_into('<III', header, 0x10 + i * 0x10, off, i * PAGE, len(seg))
        struct.pack_into('<I', header, 0x60 + i * 4, len(blob))
        header[0xA0 + i * 32:0xC0 + i * 32] = hashlib.sha256(seg).digest()
        off += len(blob)
    struct.pack_into('<I', header, 0x3C, 0x2000)
    header[0x40:0x60] = bytes(range(0xA0, 0xC0))
    return bytes(header) + b''.join(blobs)


def build_npdm():
    services = bytes([0x02]) + b'sm:' + bytes([0x80 | 6]) + b'fsp-srv' + bytes([6]) + b'nvdrv:a'[:7]
    caps = struct.pack('<4I',
                       0x7 | (59 << 4) | (28 << 10) | (0 << 16) | (3 << 24),             # thread info
                       0x0F | (0b110 << 5),                                              # SVCs 1, 2
                       0x0F | (0b1 << 5) | (1 << 29),                                    # SVC 24
                       0xFFFFFFFF)
    aci = bytearray(0x40)
    aci[0:4] = b'ACI0'
    struct.pack_into('<Q', aci, 0x10, 0x0100F43008C44800)
    srv_off = 0x40
    kc_off = srv_off + len(services)
    struct.pack_into('<6I', aci, 0x20, 0x40, 0, srv_off, len(services), kc_off, len(caps))
    aci = bytes(aci) + services + caps
    acid = bytearray(0x240)
    acid[0x200:0x204] = b'ACID'
    struct.pack_into('<I', acid, 0x20C, 3)
    struct.pack_into('<QQ', acid, 0x210, 0x0100F43008C44000, 0x0100F43008C44FFF)
    meta = bytearray(0x80)
    meta[0:4] = b'META'
    meta[0xC] = 0x03 | 0x00
    meta[0xE], meta[0xF] = 44, 3
    struct.pack_into('<I', meta, 0x14, 0x1000)
    struct.pack_into('<I', meta, 0x1C, 0x100000)
    meta[0x20:0x28] = b'Fake'.ljust(8, b'\0')
    struct.pack_into('<IIII', meta, 0x70, 0x80, len(aci), 0x80 + len(aci), len(acid))
    return bytes(meta) + aci + bytes(acid)


SYMS_MAIN = [('_ZN2nn2fs8OpenFileEv', False), ('_ZN2nn2os5SleepEv', False), ('_ZN2nn3ssl4InitEv', False),
             ('_ZN4main3fooEv', True)]
SYMS_SDK = [('_ZN2nn2fs8OpenFileEv', True), ('_ZN2nn2os5SleepEv', True), ('_ZN2nn3ssl4InitEv', True)]
STRINGS = (b'\0SDK MW+Nintendo+NintendoSDK_NX_Addon_19_3_11\0nvnBootstrapLoader\0nvnMadeUpProc\0'
           b'Havok 2024.1.0 build\0random text\0')


def write_exefs(root):
    root.mkdir(parents=True)
    (root / 'main').write_bytes(build_nso(SYMS_MAIN, STRINGS))
    (root / 'sdk').write_bytes(build_nso(SYMS_SDK))
    (root / 'main.npdm').write_bytes(build_npdm())
    return root


def write_runtime(root):
    root.mkdir()
    (root / 'host.h').write_text('#define HOST_OVERRIDE(sym, fn) x\n#define HOST_OBSERVER(sym, fn) y\n')
    (root / 'a.c').write_text('#define S_OPEN "_ZN2nn2fs8OpenFileEv"\n#define S_LONG "_ZN2nn" "2os5SleepEv"\n'
                              'HOST_OVERRIDE(S_OPEN, ov_open);\nHOST_OVERRIDE(S_LONG, ov_sleep);\n'
                              'HOST_OBSERVER("_ZN2nn3ssl4InitEv", ob);\n'
                              'HOST_OVERRIDE("_ZN2nn2gone4FuncEv", ov);\n'
                              'HOST_OVERRIDE(some_var[i], ov);\n')
    (root / 'nvn_procs.inc').write_text('NVN_PROC(nvnBootstrapLoader)\nNVN_PROC(nvnOther)\n')
    return root


class NsoTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_nso_report(self):
        for compress in (True, False):
            p = self.dir / f'main{compress}'
            p.write_bytes(build_nso(SYMS_MAIN, STRINGS, compress))
            r, nso = za_recon.analyse_nso(p)
            self.assertEqual(r['build_id'], bytes(range(0xA0, 0xC0)).hex())
            self.assertEqual(r['segments']['text']['size'], PAGE)
            self.assertEqual(r['segments']['rodata']['lz4'], compress)
            self.assertTrue(all(r['segments'][k]['header_hash_ok'] for k in ('text', 'rodata', 'data')))
            self.assertEqual(r['bss_size'], 0x2000)
            self.assertEqual(r['imports'], 3)
            self.assertEqual(r['exports'], 1)
            self.assertEqual(r['sha256'], hashlib.sha256(p.read_bytes()).hexdigest())
            self.assertEqual(len(r['sha256_image']), 64)

    def test_strings(self):
        p = self.dir / 'main'
        p.write_bytes(build_nso(SYMS_MAIN, STRINGS))
        r, _ = za_recon.analyse_nso(p)
        s = r['strings']
        self.assertEqual(s['sdk_version'], ['SDK MW+Nintendo+NintendoSDK_NX_Addon_19_3_11'])
        self.assertEqual(s['nvn_procs'], ['nvnBootstrapLoader', 'nvnMadeUpProc'])
        self.assertEqual(len(s['middleware']), 1)
        self.assertTrue(s['middleware'][0].startswith('Havok 2024.1.0'))

    def test_long_string_clipped(self):
        p = self.dir / 'main'
        p.write_bytes(build_nso(SYMS_MAIN, b'\0NintendoSDK' + b'x' * 400 + b'\0'))
        r, _ = za_recon.analyse_nso(p)
        self.assertTrue(all(len(x) <= za_recon.MAX_STR for x in r['strings']['sdk_version']))

    def test_nxnative_match(self):
        p = self.dir / 'sdk'
        data = build_nso(SYMS_SDK)
        p.write_bytes(data)
        r, _ = za_recon.analyse_nso(p)
        self.assertEqual(r['nxnative_202_match'], [])
        saved = dict(za_recon.NXNATIVE_202)
        za_recon.NXNATIVE_202['sdk'] = hashlib.sha256(data).hexdigest()[:8]
        try:
            r, _ = za_recon.analyse_nso(p)
        finally:
            za_recon.NXNATIVE_202.update(saved)
        self.assertEqual(r['nxnative_202_match'], ['file'])


class NpdmTest(unittest.TestCase):
    def test_npdm(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'main.npdm'
            p.write_bytes(build_npdm())
            r = za_recon.analyse_npdm(p)
        self.assertEqual(r['title_id'], '0100F43008C44800')
        self.assertEqual((r['main_thread_priority'], r['main_thread_core']), (44, 3))
        self.assertEqual(r['main_thread_stack_size'], 0x100000)
        self.assertEqual(r['system_resource_size'], 0x1000)
        self.assertTrue(r['is_64bit'])
        self.assertEqual(r['address_space_type'], 1)
        self.assertEqual(r['services'], ['nvdrv:a', 'sm:'])
        self.assertEqual(r['services_hosted'], ['fsp-srv'])
        self.assertEqual(r['kernel_caps']['allowed_svcs'], [1, 2, 24])
        thread = r['kernel_caps']['entries'][0]
        self.assertEqual((thread['lowest_priority'], thread['highest_priority'], thread['max_core']), (59, 28, 3))
        self.assertEqual(r['acid']['title_id_max'], '0100F43008C44FFF')

    def test_bad_magic(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'main.npdm'
            p.write_bytes(b'\0' * 0x100)
            with self.assertRaises(ValueError):
                za_recon.analyse_npdm(p)


class HostTest(unittest.TestCase):
    def test_parse_host_functions(self):
        with tempfile.TemporaryDirectory() as d:
            host = za_recon.parse_host_functions(write_runtime(Path(d) / 'runtime'))
        self.assertEqual(host['override'], {'_ZN2nn2fs8OpenFileEv', '_ZN2nn2os5SleepEv', '_ZN2nn2gone4FuncEv'})
        self.assertEqual(host['observer'], {'_ZN2nn3ssl4InitEv'})
        self.assertEqual(host['unresolved'], 1)

    def test_real_runtime_parses(self):
        host = za_recon.parse_host_functions(ROOT / 'runtime')
        self.assertGreater(len(host['override']), 50)

    def test_namespace(self):
        f = za_recon.mangled_namespace
        self.assertEqual(f('_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci'), 'nn::fs')
        self.assertEqual(f('_ZN2nn3ssl2v14InitEv'), 'nn::ssl')
        self.assertEqual(f('_ZNK2nn2os4Impl3GetEv'), 'nn::os')
        self.assertEqual(f('_Z6helperv'), '(global)')
        self.assertEqual(f('memcpy'), '(c)')
        self.assertEqual(f('_ZN3FooE'), 'Foo')


class ExefsTest(unittest.TestCase):
    def test_analyse_exefs_and_cli(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            exefs = write_exefs(d / 'exefs')
            runtime = write_runtime(d / 'runtime')
            r = za_recon.analyse_exefs(exefs, runtime)
            self.assertEqual([m['name'] for m in r['modules']], ['main', 'sdk'])
            imp = r['imports']['modules']['main']
            self.assertEqual(imp['providers'], {'sdk': 3})
            self.assertEqual(imp['sdk_imports'], 3)
            self.assertEqual(imp['overridden'], 3)
            self.assertEqual(imp['sdk_not_overridden'], 0)
            self.assertEqual(r['imports']['runtime_overrides_unused_by_this_game'], 1)
            self.assertEqual(r['nvn']['asked_by_main'], 2)
            self.assertEqual(r['nvn']['known_to_runtime'], 1)
            self.assertEqual(r['nvn']['unknown_names'], ['nvnMadeUpProc'])
            # without the observer the ssl symbol shows up as an unoverridden sdk export
            (runtime / 'a.c').write_text('HOST_OVERRIDE("_ZN2nn2fs8OpenFileEv", f);\n')
            imp = za_recon.analyse_exefs(exefs, runtime)['imports']['modules']['main']
            self.assertEqual(imp['sdk_not_overridden_by_namespace'], {'nn::os': 1, 'nn::ssl': 1})
            self.assertEqual(imp['sdk_not_overridden_symbols'], ['_ZN2nn2os5SleepEv', '_ZN2nn3ssl4InitEv'])

            out = d / 'out' / 'report.json'
            self.assertEqual(za_recon.main(['--exefs', str(exefs), '--out', str(out)]), 0)
            report = json.loads(out.read_text(encoding='utf-8'))
            self.assertEqual(report['dumps']['exefs']['npdm']['title_id'], '0100F43008C44800')
            self.assertIn('main.npdm', out.with_suffix('.md').read_text(encoding='utf-8'))
            # metadata only: the report is far smaller than the code it describes and carries no segment bytes
            self.assertLess(out.stat().st_size, 200_000)

    def test_demangle_without_tool(self):
        self.assertIsNone(za_recon.demangle(['_ZN2nn2fs8OpenFileEv'], None))
        exe = za_recon.find_demangler()
        if exe:
            self.assertEqual(za_recon.demangle(['_ZN2nn2fs8OpenFileEv'], exe), ['nn::fs::OpenFile()'])

    def test_cli_requires_inputs(self):
        with self.assertRaises(SystemExit):
            za_recon.main(['--out', 'x.json'])


if __name__ == '__main__':
    unittest.main()

"""tools/game_profile.py and the profiles under games/: parsing, validation and the C for modules.c. No game files.

Run: python tests/game_profile_test.py
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

import game_profile  # noqa: E402
from game_profile import ProfileError, parse  # noqa: E402

MINIMAL = {'game': {'name': 'X', 'program_id': '0100000000010000'}, 'versions': {'v100': {'display': '1.0.0'}}}


class Profiles(unittest.TestCase):
    def test_every_profile_loads(self):
        games = [p.name for p in (ROOT / 'games').iterdir() if (p / 'game.toml').is_file()]
        self.assertIn('za', games)
        for g in games:
            game = game_profile.load(g)
            for key in game.versions:
                src = game_profile.c_source(game, key)
                self.assertIn('const RtGame rt_game = {', src)
                self.assertIn(f'.program_hex = "{game.program_hex}"', src)

    def test_za(self):
        g = game_profile.load('za')
        self.assertEqual(g.program_hex, '0100F43008C44000')
        self.assertEqual(g.npdm, {'priority': 44, 'core': 0, 'stack': 0x100000})
        src = game_profile.c_source(g, 'v202')
        self.assertIn('.npdm_priority = 44,', src)
        self.assertIn('.ninits = 0,', src)
        self.assertIn('.boot_checkpoint_ret = 0x0ull,', src)
        self.assertIn('"Pok\\303\\251mon Legends: Z-A"', src)   # UTF-8 kept as octal escapes

    def test_unknown_version_gives_an_empty_version(self):
        src = game_profile.c_source(game_profile.load('za'), 'v999')
        self.assertIn('.ninits = 0,', src)

    def test_build_game_glue_has_the_profile(self):
        import build_game
        glue = build_game.module_glue([('main', 0x7000000000, 0x1000)], [], {}, {
            'exefs': Path('/e'), 'romfs': Path('/r'), 'profile': Path('/p')}, 'v202', game_profile.load('za'))
        self.assertIn('const int rt_game_version = 202;', glue)
        self.assertIn('.id = "za",', glue)


class Validation(unittest.TestCase):
    def bad(self, mutate):
        import copy
        d = copy.deepcopy(MINIMAL)
        mutate(d)
        with self.assertRaises(ProfileError):
            parse(d, 't')

    def test_minimal_is_valid(self):
        g = parse(MINIMAL, 't')
        self.assertEqual(g.version('v100').number, 100)
        with self.assertRaises(ProfileError):
            g.version('v1')

    def test_rejections(self):
        self.bad(lambda d: d['game'].pop('program_id'))
        self.bad(lambda d: d['game'].update(program_id='0x0100'))
        self.bad(lambda d: d['game'].update(program_id=0x0100000000010000))
        self.bad(lambda d: d.update(versions={}))
        self.bad(lambda d: d['versions'].update(x1={'display': '1.0.0'}))
        self.bad(lambda d: d['versions']['v100'].update(display='1.0'))
        self.bad(lambda d: d['versions']['v100'].update(typo=1))
        self.bad(lambda d: d['versions']['v100'].update(inits=[['main']]))
        self.bad(lambda d: d['versions']['v100'].update(boot_nvn=-1))
        self.bad(lambda d: d.update(npdm={'priority': 64}))
        self.bad(lambda d: d.update(npdm={'core': 4}))
        self.bad(lambda d: d.update(npdm={'stack': 0x100001}))
        self.bad(lambda d: d.update(npdm={'prio': 44}))


if __name__ == '__main__':
    unittest.main()

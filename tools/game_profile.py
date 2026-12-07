"""Game profiles: games/<game>/game.toml, the per-game values the build bakes into modules.c (runtime/game.h).

A profile holds identities, addresses and counts only, never game data:

  [game]      name, program_id (16 hex digits), update_id (optional)
  [npdm]      optional: priority, core, stack of the main thread. Listed, they are checked against main.npdm at boot;
              left out, the runtime takes them from main.npdm.
  [versions.<key>]   one per supported build, the key being what --version takes (v0, v143, v202...):
              display ("1.4.3"), and optionally boot_checkpoint / boot_nvn (return addresses in main of nnMain's
              nn::oe::SetFocusHandlingMode call and of the first nvnBootstrapLoader call, checked by --boot) and inits
              (the init_array sizes in DT_INIT order, [[module, entries], ...]).

Usage: game_profile.py [--game za] [--version v202] [--c]   prints the profile, or with --c the C that modules.c gets.
"""
import argparse
import sys
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GAMES = ROOT / 'games'
DEFAULT_GAME = 'za'
MAX_INITS = 12   # runtime/game.h RT_GAME_MAX_INITS


class ProfileError(ValueError):
    pass


@dataclass
class Version:
    key: str
    display: str
    boot_checkpoint: int = 0
    boot_nvn: int = 0
    inits: list = field(default_factory=list)   # [(module, entries)]

    @property
    def number(self):
        """1.4.3 -> 143, 2.0.2 -> 202: the runtime's rt_game_version."""
        return int(self.display.replace('.', ''))


@dataclass
class Game:
    id: str
    name: str
    program_id: int
    update_id: int
    npdm: dict
    versions: dict   # key -> Version

    @property
    def program_hex(self):
        return f'{self.program_id:016X}'

    def version(self, key):
        if key not in self.versions:
            raise ProfileError(f'{self.id}: no version {key} (known: {", ".join(self.versions)})')
        return self.versions[key]

    def display_versions(self):
        return {k: v.display for k, v in self.versions.items()}


def _hex_id(value, what):
    if not isinstance(value, str) or len(value) != 16:
        raise ProfileError(f'{what} must be 16 hex digits as a string, not {value!r}')
    try:
        return int(value, 16)
    except ValueError:
        raise ProfileError(f'{what} must be 16 hex digits, not {value!r}') from None


def _uint(value, what, bits=64):
    if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value < 1 << bits:
        raise ProfileError(f'{what} must be an unsigned integer, not {value!r}')
    return value


def parse(data, game_id):
    """Game from the parsed TOML of a profile."""
    g = data.get('game') or {}
    if 'name' not in g or 'program_id' not in g:
        raise ProfileError(f'{game_id}: [game] needs name and program_id')
    npdm = data.get('npdm') or {}
    unknown = set(npdm) - {'priority', 'core', 'stack'}
    if unknown:
        raise ProfileError(f'{game_id}: unknown [npdm] keys {sorted(unknown)}')
    if 'priority' in npdm and not 0 <= _uint(npdm['priority'], 'npdm.priority') <= 63:
        raise ProfileError(f'{game_id}: npdm.priority must be 0..63')
    if 'core' in npdm and not 0 <= _uint(npdm['core'], 'npdm.core') <= 3:
        raise ProfileError(f'{game_id}: npdm.core must be 0..3')
    if 'stack' in npdm and (not _uint(npdm['stack'], 'npdm.stack') or npdm['stack'] & 0xfff):
        raise ProfileError(f'{game_id}: npdm.stack must be a non-zero multiple of 4 KiB')
    versions = {}
    for key, v in (data.get('versions') or {}).items():
        if not key.startswith('v') or not key[1:].isdigit():
            raise ProfileError(f'{game_id}: version key {key!r} must be v<digits>')
        unknown = set(v) - {'display', 'boot_checkpoint', 'boot_nvn', 'inits'}
        if unknown:
            raise ProfileError(f'{game_id} {key}: unknown keys {sorted(unknown)}')
        display = v.get('display')
        if not isinstance(display, str) or not all(p.isdigit() for p in display.split('.')) or display.count('.') != 2:
            raise ProfileError(f'{game_id} {key}: display must look like "1.4.3", not {display!r}')
        inits = []
        for row in v.get('inits', []):
            if not (isinstance(row, list) and len(row) == 2 and isinstance(row[0], str)):
                raise ProfileError(f'{game_id} {key}: inits rows are [module, entries], not {row!r}')
            inits.append((row[0], _uint(row[1], f'{key} inits {row[0]}')))
        if len(inits) > MAX_INITS:
            raise ProfileError(f'{game_id} {key}: more than {MAX_INITS} inits rows')
        versions[key] = Version(key, display, _uint(v.get('boot_checkpoint', 0), f'{key} boot_checkpoint'),
                                _uint(v.get('boot_nvn', 0), f'{key} boot_nvn'), inits)
    if not versions:
        raise ProfileError(f'{game_id}: no [versions.*] table')
    upd = g.get('update_id')
    return Game(game_id, g['name'], _hex_id(g['program_id'], f'{game_id} program_id'),
                _hex_id(upd, f'{game_id} update_id') if upd is not None else 0, npdm, versions)


def load(game_id=DEFAULT_GAME, games=GAMES):
    path = Path(games) / game_id / 'game.toml'
    if not path.is_file():
        known = sorted(p.name for p in Path(games).iterdir() if (p / 'game.toml').is_file()) if Path(games).is_dir() else []
        raise ProfileError(f'no game profile {path} (known: {", ".join(known) or "none"})')
    with path.open('rb') as f:
        return parse(tomllib.load(f), game_id)


def c_string(s):
    return '"' + ''.join(c if c.isascii() and c.isprintable() and c not in '"\\' else
                         ''.join(f'\\{b:03o}' for b in c.encode('utf-8')) for c in s) + '"'


def c_source(game, version_key):
    """The rt_game definition for modules.c (runtime/game.h), for one version of the game."""
    v = game.version(version_key) if version_key in game.versions else Version(version_key, '0.0.0')
    n = game.npdm
    inits = ', '.join(f'{{{c_string(m)}, {e}}}' for m, e in v.inits) or '{0}'
    return '\n'.join([
        f'const RtGame rt_game = {{',
        f'    .id = {c_string(game.id)},',
        f'    .name = {c_string(game.name)},',
        f'    .program_id = {game.program_id:#018x}ull,',
        f'    .program_hex = {c_string(game.program_hex)},',
        f'    .npdm_priority = {n.get("priority", -1)},',
        f'    .npdm_core = {n.get("core", -1)},',
        f'    .npdm_stack = {n.get("stack", 0):#x}ull,',
        f'    .boot_checkpoint_ret = {v.boot_checkpoint:#x}ull,',
        f'    .boot_nvn_ret = {v.boot_nvn:#x}ull,',
        f'    .ninits = {len(v.inits)},',
        f'    .inits = {{{inits}}},',
        '};', ''])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--game', default=DEFAULT_GAME)
    ap.add_argument('--version')
    ap.add_argument('--c', action='store_true', help='print the C for modules.c')
    a = ap.parse_args()
    try:
        g = load(a.game)
        if a.c:
            print(c_source(g, a.version or next(reversed(g.versions))))
        else:
            print(f'{g.id}: {g.name}, program {g.program_hex}')
            for v in g.versions.values():
                print(f'  {v.key} {v.display} checkpoint={v.boot_checkpoint:#x} nvn={v.boot_nvn:#x} inits={v.inits}')
    except ProfileError as e:
        sys.exit(f'game_profile: {e}')


if __name__ == '__main__':
    main()

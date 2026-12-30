"""Every Russian text the launcher and the setup can show has an English twin beside it.

In launcher-lumen a Russian literal is followed by its English one, as in tr("Русский", "English") or {"Русский",
"English"} (lang.hpp); in installer/prepare_za.py and tools/za_dlc.py it is the first of a (Russian, English) pair. The
pairs must take the same printf arguments. Source only: nothing is built or run.
"""
import ast
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CYRILLIC = re.compile('[а-яА-ЯёЁ]')
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|(?P<string>L?"(?:\\.|[^"\\\n])*")|\'(?:\\.|[^\'\\\n])*\'|\s+|\w+|.', re.S)
PRINTF = re.compile(r'%[-+ 0#]*\d*(?:\.\d+)?(?:ll|l|z)?[diuxXfs]')
SAME_IN_BOTH = {'Русский'}   # the language's own name


def tokens(source):
    """Strings (adjacent literals joined) and everything else, without comments and space."""
    out = []
    for match in TOKEN.finditer(source):
        text = match.group(0)
        if match.group('string'):
            body = text[text.index('"') + 1:-1]
            if out and out[-1][0] == 'string':
                out[-1] = ('string', out[-1][1] + body, out[-1][2])
            else:
                out.append(('string', body, source.count('\n', 0, match.start()) + 1))
        elif not (text.isspace() or text.startswith(('//', '/*'))):
            out.append(('code', text, 0))
    return out


class LauncherTexts(unittest.TestCase):
    def test_launcher_sources(self):
        base = ROOT / 'launcher-lumen'
        files = [p for p in sorted(base.rglob('*')) if p.suffix in ('.cpp', '.hpp', '.h')
                 and not {'third_party', 'tests'} & set(p.relative_to(base).parts)]
        self.assertTrue(files)
        bad = []
        for path in files:
            found = tokens(path.read_text(encoding='utf-8'))
            for i, (kind, text, line) in enumerate(found):
                if kind != 'string' or not CYRILLIC.search(text) or text in SAME_IN_BOTH:
                    continue
                where = f'{path.relative_to(ROOT)}:{line}: "{text}"'
                after = found[i + 1:i + 3]
                if len(after) < 2 or after[0][1] != ',' or after[1][0] != 'string' or CYRILLIC.search(after[1][1]):
                    bad.append(where + ' has no English text after it')
                elif PRINTF.findall(text) != PRINTF.findall(after[1][1]):
                    bad.append(where + ' and its English text take different arguments')
        self.assertEqual(bad, [], '\n'.join(bad))

    def test_setup_scripts(self):
        bad = []
        for name in ('installer/prepare_za.py', 'tools/za_dlc.py'):
            tree = ast.parse((ROOT / name).read_text(encoding='utf-8'))
            paired = set()
            for node in ast.walk(tree):
                pair = None
                if isinstance(node, ast.Call) and getattr(node.func, 'id', None) == 'tr' and len(node.args) == 2:
                    pair = node.args
                elif isinstance(node, ast.Tuple) and len(node.elts) == 2:
                    pair = node.elts
                if pair and not CYRILLIC.search(ast.unparse(pair[1])):
                    paired.update(id(n) for n in ast.walk(pair[0]))
            for node in ast.walk(tree):
                if isinstance(node, ast.JoinedStr) and id(node) in paired:
                    paired.update(id(n) for n in ast.walk(node))
            docstrings = {id(n.value) for n in ast.walk(tree) if isinstance(n, ast.Expr)}
            for node in ast.walk(tree):
                if (isinstance(node, ast.Constant) and isinstance(node.value, str) and CYRILLIC.search(node.value)
                        and id(node) not in paired | docstrings):
                    bad.append(f'{name}:{node.lineno}: {node.value!r} has no English text')
        self.assertEqual(bad, [], '\n'.join(bad))


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])

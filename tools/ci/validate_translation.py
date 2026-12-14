"""Structure check of ru-patcher/data/ru/dat_ru.json: {file: {message id: text}}.

Needs no game files, so it runs in CI. It cannot judge the meaning of a line or compare it with the original.
"""
import json
import re
import sys
from pathlib import Path

PATH = Path(__file__).resolve().parents[2] / 'ru-patcher' / 'data' / 'ru' / 'dat_ru.json'
BAD_CHARS = re.compile('[\x00-\x08\x0b\x0c\x0e-\x1f\ud800-\udfff￾￿�]')


def main():
    data = json.loads(PATH.read_text(encoding='utf-8'))
    problems = []
    if not isinstance(data, dict) or not data:
        sys.exit('dat_ru.json: expected a non-empty object')
    lines = 0
    for name, msgs in data.items():
        if not isinstance(name, str) or not name.endswith('.dat'):
            problems.append(f'{name!r}: file name is not a .dat path')
        if not isinstance(msgs, dict):
            problems.append(f'{name}: expected an object of message ids')
            continue
        for mid, text in msgs.items():
            lines += 1
            if not mid.isdigit():
                problems.append(f'{name}[{mid!r}]: id is not a number')
            if not isinstance(text, str):
                problems.append(f'{name}[{mid}]: text is {type(text).__name__}, not a string')
            elif BAD_CHARS.search(text):
                problems.append(f'{name}[{mid}]: control or invalid character in {text[:40]!r}')
            elif text.count('{') != text.count('}'):
                problems.append(f'{name}[{mid}]: unbalanced braces in {text[:40]!r}')
    print(f'dat_ru.json: {len(data)} files, {lines} lines, {len(problems)} problems')
    for p in problems[:50]:
        print('  ' + p)
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())

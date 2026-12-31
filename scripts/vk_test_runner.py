"""Emit one plain CMD runner for the three sets of guest executables in a test kit."""
from pathlib import Path
import argparse
import re


def write_runner(root, commit):
    if not re.fullmatch(r'[0-9a-f]{40}', commit):
        raise ValueError('Supply the full GitHub commit SHA')
    tests = sorted(p.stem for p in (Path(__file__).resolve().parents[1] / 'tests/guest').glob('vk_*.expected'))
    header = f'PocketNT 1C.6 protocol v8 clean-gamepad {commit}'
    lines = ['@echo off', f'rem {header}', 'cd /d "%~dp0"', 'if not exist logs mkdir logs',
             f'echo {header} RUN>logs\\summary.log']
    for abi in ('arm64', 'x64', 'x86'):
        log = f'logs\\{abi}.txt'
        lines.append(f'echo {header} {abi}>{log}')
        for test in tests:
            if not (root / abi / (test + '.exe')).is_file():
                raise FileNotFoundError(f'{abi}/{test}.exe')
            name = f'{abi}-{test}'
            lines += [f'echo Running {name}', f'echo === {name} ===>>{log}',
                      f'{abi}\\{test}.exe >>{log} 2>&1', 'set PNT_RC=%errorlevel%',
                      f'echo [exit %PNT_RC%]>>{log}', f'echo {name} [exit %PNT_RC%]>>logs\\summary.log']
    lines += ['echo Finished. Check logs against expected.', 'set PNT_RC=']
    (root / 'RUN-ALL.cmd').write_bytes(('\r\n'.join(lines) + '\r\n').encode('ascii'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path)
    parser.add_argument('commit')
    args = parser.parse_args()
    write_runner(args.root, args.commit)

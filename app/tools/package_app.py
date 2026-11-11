#!/usr/bin/env python3
"""Release zip for Ghost Stream, after `npm run build -- --app-dir app/ps5-stream`.

usage: package_app.py <ps5-react dir> <out.zip>

The eboot keeps a few source paths from library asserts. They are rewritten to
a neutral path of the same length, the ELF is signed again with PS5 React's own
tool, and the zip (one PPSA99460 folder) is checked for any path left over.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import zipfile

APP = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'ps5-stream')
TITLE = json.load(open(os.path.join(APP, 'app.json')))['titleId']
HOME = os.path.expanduser('~').encode()  # /Users/<name>
NEUTRAL = b'/Users/' + b'build'[:len(HOME) - 7].ljust(len(HOME) - 7, b'_')


def main():
    react, out = sys.argv[1:3]
    build = os.path.join(react, '.build/ps5-stream/ps5')
    app = os.path.join(react, 'dist', TITLE)
    tool = os.path.join(build, 'host/ps5-native-tool')
    elf = open(os.path.join(build, 'eboot.elf'), 'rb').read()
    clean = os.path.join(build, 'eboot.clean.elf')
    open(clean, 'wb').write(elf.replace(HOME + b'/', NEUTRAL + b'/'))
    subprocess.run([tool, 'self', '--sign', '--in', clean, '--out', os.path.join(app, 'eboot.bin'),
                    '--magic', '0x1D3D154F'], check=True)
    subprocess.run([tool, 'self', '--inspect', '--file', os.path.join(app, 'eboot.bin')], check=True,
                   stdout=subprocess.DEVNULL)
    # PS5 React's verify.py checks the files against its build receipt.
    receipt_path = os.path.join(react, 'dist', TITLE + '.receipt.json')
    receipt = json.load(open(receipt_path))
    receipt['files']['eboot.bin'] = hashlib.sha256(open(os.path.join(app, 'eboot.bin'), 'rb').read()).hexdigest()
    open(receipt_path, 'w').write(json.dumps(receipt, indent=2) + '\n')
    leaks = []
    tmp = out + '.tmp'
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as package:
        for root, dirs, files in os.walk(app):
            dirs.sort()
            for name in sorted(files):
                if name.startswith('.'):
                    continue
                path = os.path.join(root, name)
                data = open(path, 'rb').read()
                if HOME in data or b'@hotmail' in data or b'@gmail' in data:
                    leaks.append(path)
                package.write(path, os.path.relpath(path, os.path.dirname(app)))
    if leaks:
        os.remove(tmp)
        sys.exit('personal paths left in: ' + ', '.join(leaks))
    shutil.move(tmp, out)
    shutil.copy2(out, os.path.join(react, 'dist', TITLE + '.zip'))
    print(out)


if __name__ == '__main__':
    main()

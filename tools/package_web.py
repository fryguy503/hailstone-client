#!/usr/bin/env python3
"""Pack the browser build and its launcher for players (docs/web.md "The launcher").

    tools/package_web.py --build build-web --out dist-web [--platform linux-x64 ...] [--release --notes URL]

With --release it also adds them to the release's update manifest in --out, as tools/make_update.py does the desktop
client's (docs/updater.md "Making a release").

Each package is a folder like the desktop client's (docs/layout.md) with the launcher in place of the client's program.
All of them are made on one computer: Go builds for every system.
"""
import argparse
import concurrent.futures
import os
import pathlib
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import make_update

ROOT = pathlib.Path(__file__).resolve().parent.parent
PAGE = ('index.html', 'hailstone.js')  # web/, as they are now: the build copies them only when it links
PROGRAM = ('hailstone-client.mjs', 'hailstone-client.wasm', 'hailstone-client.data')
FOLDERS = ('ui', 'icons', 'pictures', 'flora', 'scenes', 'fonts')  # as CMakeLists.txt installs them for the desktop
KEY = ROOT / 'update-key.pub'
LIST = 'files.txt'  # in the program's folder: every file of the package, for the update after it (web/launcher/install.go)
FILES = {'CHANGELOG.md': 'CHANGELOG.md', 'LICENSE': 'LICENSE.txt', 'NOTICE.md': 'NOTICE.md', 'THIRD_PARTY.md': 'THIRD_PARTY.md',
         'licenses/nameplate-manager.txt': 'licenses/nameplate-manager.txt', 'licenses/meshoptimizer.txt': 'licenses/meshoptimizer.txt',
         'licenses/go.txt': 'licenses/go.txt'}
PLATFORMS = {'linux-x64': [('linux', 'amd64')], 'linux-arm64': [('linux', 'arm64')], 'windows-x64': [('windows', 'amd64')],
             'macos': [('darwin', 'arm64'), ('darwin', 'amd64')]}
README = """Hailstone for a web browser (experimental)

Start: {start}
Hailstone opens in a window of Chrome, Edge, Brave or Chromium, or else in your default browser. Choose your
EverQuest folder there; it is only read. Settings, servers and logs are kept in {where}.
The program ends by itself a minute after its last window is closed.
{more}
Another browser: the browser= line in launcher.ini.
The page says when a new version is out, and installs it when you ask.
"""
MAC = """
macOS blocks a downloaded program that Apple has not checked. Clear that once, in Terminal, for this folder:
    xattr -dr com.apple.quarantine "<this folder>"
Without it, or with Hailstone.app moved out of this folder, the settings are in Library/Application Support/Hailstone.
"""


def version():
    """The release's, with its label: what the updater compares."""
    text = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
    label = re.search(r'^set\(HAILSTONE_VERSION_LABEL "([^"]*)"\)', text, re.MULTILINE)[1]
    return re.search(r'project\(hailstone VERSION ([\d.]+)', text)[1] + (f'-{label}' if label else '')


def build_launcher(system, machine, out):
    flags = f'-s -w -X main.version={version()} -X main.updateKey={make_update.read_key(KEY)}' + (' -H=windowsgui' if system == 'windows' else '')
    subprocess.run(['go', 'build', '-trimpath', '-ldflags', flags, '-o', str(out), '.'], cwd=ROOT / 'web/launcher', check=True,
                   env=os.environ | {'GOOS': system, 'GOARCH': machine, 'CGO_ENABLED': '0'})
    return out.read_bytes()


def universal(programs):
    """One macOS program for both processors: a table, then each program at a 16 KB boundary."""
    kinds = {'arm64': (0x0100000C, 0), 'amd64': (0x01000007, 3)}
    head, body, at = struct.pack('>II', 0xCAFEBABE, len(programs)), b'', 1 << 14
    for machine, program in programs:
        head += struct.pack('>IIIII', *kinds[machine], at, len(program), 14)
        body += program + bytes(-len(program) % (1 << 14))
        at = (1 << 14) + len(body)
    return head.ljust(1 << 14, b'\0') + body


def icon(png):
    """An .icns with the one picture in it."""
    width = struct.unpack_from('>I', png, 16)[0]
    kind = {128: b'ic07', 256: b'ic08', 512: b'ic09', 1024: b'ic10'}.get(width)
    if not kind:
        return None
    return b'icns' + struct.pack('>I', 16 + len(png)) + kind + struct.pack('>I', 8 + len(png)) + png


def tracked(folder):
    names = subprocess.run(['git', 'ls-files', '-z', folder], cwd=ROOT, check=True, capture_output=True).stdout
    return [name for name in names.decode().split('\0') if name]


def contents(platform, site, work):
    """(path in the folder, bytes, may be run)"""
    mac = platform == 'macos'
    program = 'Hailstone.app/Contents/Resources/program/' if mac else 'program/'
    built = [(machine, build_launcher(system, machine, work / f'{system}-{machine}')) for system, machine in PLATFORMS[platform]]
    if mac:
        yield 'Hailstone.app/Contents/MacOS/Hailstone', universal(built), True
        info = {'CFBundleName': 'Hailstone', 'CFBundleIdentifier': 'org.projecthailstone.web', 'CFBundleExecutable': 'Hailstone',
                'CFBundlePackageType': 'APPL', 'CFBundleShortVersionString': version().partition('-')[0], 'CFBundleVersion': version().partition('-')[0],
                'LSMinimumSystemVersion': '12.0', 'LSUIElement': True}  # no Dock icon: the browser's window has one
        picture = icon((ROOT / 'icons/hailstone.png').read_bytes())
        if picture:
            info['CFBundleIconFile'] = 'hailstone.icns'
            yield 'Hailstone.app/Contents/Resources/hailstone.icns', picture, False
        yield 'Hailstone.app/Contents/Info.plist', plistlib.dumps(info), False
    else:
        yield 'Hailstone.exe' if platform.startswith('windows') else 'Hailstone', built[0][1], True
    for name in PAGE:
        yield program + name, (ROOT / 'web' / name).read_bytes(), False
    for name in PROGRAM:
        yield program + name, (site / name).read_bytes(), False
    for folder in FOLDERS:
        for name in tracked(folder):
            yield name, (ROOT / name).read_bytes(), False
    for name in tracked('web/fonts'):  # where cmake/WebClient.cmake has them for the page
        yield 'fonts/more/' + pathlib.PurePosixPath(name).name, (ROOT / name).read_bytes(), False
    for name, target in FILES.items():
        yield target, (ROOT / name).read_bytes(), False
    text = README.format(start='open Hailstone.app' if mac else 'run Hailstone.exe' if platform.startswith('windows') else 'run ./Hailstone',
                         where='this folder', more=MAC if mac else '')
    yield 'README.txt', text.encode(), False


def pack(platform, site, out):
    name = f'hailstone-web-{version()}-{platform}'
    target = out / (name + '.zip')
    with tempfile.TemporaryDirectory() as work:
        files = list(contents(platform, site, pathlib.Path(work)))
    inside = 'Hailstone.app/Contents/Resources/program/' if platform == 'macos' else 'program/'
    names = sorted([path for path, _, _ in files] + [inside + LIST])
    for path in names:
        if not make_update.is_safe_zip_path(path) or make_update.is_player_path(path):
            sys.exit(f'{path}: a name an update may not write')
    if len({path.lower() for path in names}) != len(names):
        sys.exit('two files differ only in case')
    files.append((inside + LIST, ('\n'.join(names) + '\n').encode(), False))
    with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as archive:
        for path, data, runs in files:
            entry = zipfile.ZipInfo(f'{name}/{path}', time.localtime()[:6])
            entry.create_system, entry.compress_type = 3, zipfile.ZIP_DEFLATED  # Unix: the permissions are taken
            entry.external_attr = (0o100755 if runs else 0o100644) << 16
            archive.writestr(entry, data)
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--build', type=pathlib.Path, default=ROOT / 'build-web', help='the browser build (docs/web.md "Building")')
    parser.add_argument('--out', type=pathlib.Path, default=ROOT / 'dist-web')
    parser.add_argument('--platform', action='append', choices=PLATFORMS, help='repeatable; default: all')
    parser.add_argument('--release', action='store_true', help='add the packages to the update manifest in --out')
    parser.add_argument('--notes', default='', help="with --release: the release's page")
    args = parser.parse_args()
    site = args.build / 'web'
    missing = [name for name in PROGRAM if not (site / name).is_file()]
    if missing:
        sys.exit(f'{site} has no {", ".join(missing)}: build the browser build first')
    if not shutil.which('go'):
        sys.exit('Go is needed (go.dev)')
    if args.release and version().encode() not in (site / 'hailstone-client.wasm').read_bytes():
        sys.exit(f'{site}/hailstone-client.wasm is not {version()}: build the browser build again')
    args.out.mkdir(parents=True, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        platforms = args.platform or list(PLATFORMS)
        for platform, target in zip(platforms, pool.map(lambda platform: pack(platform, site, args.out), platforms)):
            print(f'{target}  {target.stat().st_size / 1e6:.1f} MB', flush=True)
            if args.release:
                make_update.add_to_manifest(args.out, version(), f'web-{platform}', args.notes, [('core', target.name, '')])


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""tools/package_web.py: the browser build's packages (docs/web.md "The launcher")."""
import importlib.util
import pathlib
import plistlib
import struct
import tempfile
import unittest
import unittest.mock
import zipfile

TOOL = pathlib.Path(__file__).resolve().parent.parent / 'tools' / 'package_web.py'
spec = importlib.util.spec_from_file_location('hailstone_package_web', TOOL)
package_web = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package_web)


class PackageTest(unittest.TestCase):
    def pack(self, platform):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        site = pathlib.Path(work.name) / 'web'
        site.mkdir()
        for name in package_web.PROGRAM:
            (site / name).write_text(name)
        with unittest.mock.patch.object(package_web, 'build_launcher', lambda system, machine, out: f'{system} {machine}'.encode()):
            return package_web.pack(platform, site, pathlib.Path(work.name))

    def test_the_folders(self):
        with zipfile.ZipFile(self.pack('linux-x64')) as archive:
            files = {entry.filename.partition('/')[2]: entry for entry in archive.infolist()}
            listed = archive.read(files['program/files.txt']).decode().splitlines()
        self.assertEqual(sorted(files), listed)  # what the next update takes away when it has it no more
        self.assertEqual(files['Hailstone'].external_attr >> 16, 0o100755)
        self.assertEqual(files['README.txt'].external_attr >> 16, 0o100644)
        for name in ('program/index.html', 'program/hailstone-client.wasm', 'ui/modern/ui.ini', 'fonts/Roboto-Regular.ttf',
                     'fonts/more/Lato-Regular.ttf', 'fonts/more/Lato-OFL.txt', 'LICENSE.txt', 'licenses/go.txt', 'CHANGELOG.md'):
            self.assertIn(name, files)
        with zipfile.ZipFile(self.pack('windows-x64')) as archive:
            files = {name.partition('/')[2] for name in archive.namelist()}
        self.assertLessEqual({'Hailstone.exe', 'program/index.html', 'ui/modern/ui.ini'}, files)

    def test_the_macos_app(self):
        with zipfile.ZipFile(self.pack('macos')) as archive:
            entries = {entry.filename.partition('/')[2]: entry for entry in archive.infolist()}
            info = plistlib.loads(archive.read(entries['Hailstone.app/Contents/Info.plist']))
        program = entries['Hailstone.app/Contents/MacOS/' + info['CFBundleExecutable']]
        self.assertEqual(program.external_attr >> 16, 0o100755)
        self.assertIn('Hailstone.app/Contents/Resources/' + info['CFBundleIconFile'], entries)
        self.assertIn('Hailstone.app/Contents/Resources/program/index.html', entries)
        self.assertIn('ui/modern/ui.ini', entries)  # beside the app: how it knows its folder (findPlaces)

    def test_the_version_is_the_releases(self):
        cmake = '\n'.join(['project(hailstone VERSION 1.2.3 LANGUAGES C CXX)', 'set(HAILSTONE_VERSION_LABEL "beta")',
                           '  set(HAILSTONE_VERSION_LABEL "nightly")'])
        with unittest.mock.patch.object(pathlib.Path, 'read_text', lambda *_, **__: cmake):
            self.assertEqual(package_web.version(), '1.2.3-beta')
        with unittest.mock.patch.object(pathlib.Path, 'read_text', lambda *_, **__: cmake.replace('"beta"', '""')):
            self.assertEqual(package_web.version(), '1.2.3')

    def test_a_player_path_stops_it(self):
        with unittest.mock.patch.object(package_web, 'contents', lambda *_: [('hailstone.ini', b'', False)]):
            with self.assertRaises(SystemExit):
                self.pack('linux-x64')

    def test_a_release(self):
        with tempfile.TemporaryDirectory() as work:
            out, site = pathlib.Path(work) / 'release', pathlib.Path(work) / 'web'
            out.mkdir()
            site.mkdir()
            desktop = 'package linux-x64 core 5 ' + 'ab' * 32 + ' desktop.zip'
            (out / 'hailstone-update.txt').write_text(f'hailstone-update 1\nversion {package_web.version()}\n{desktop}\n')
            for name in package_web.PROGRAM:
                (site / name).write_text(name)
            run = lambda: unittest.mock.patch('sys.argv', ['', '--build', work, '--out', str(out), '--platform', 'macos', '--release'])
            with unittest.mock.patch.object(package_web, 'build_launcher', lambda *_: b'x'):
                with run(), self.assertRaises(SystemExit):  # another version's client
                    package_web.main()
                (site / 'hailstone-client.wasm').write_text(package_web.version())
                with run():
                    package_web.main()
            lines = (out / 'hailstone-update.txt').read_text().splitlines()
            self.assertIn(desktop, lines)
            name = f'hailstone-web-{package_web.version()}-macos.zip'
            self.assertEqual(lines[-1].split()[:4], ['package', 'web-macos', 'core', str((out / name).stat().st_size)])

    def test_a_program_for_both_processors(self):
        parts = [('arm64', b'a' * 20000), ('amd64', b'x' * 5)]
        whole = package_web.universal(parts)
        magic, count = struct.unpack_from('>II', whole)
        self.assertEqual((magic, count), (0xCAFEBABE, 2))
        for i, (_, program) in enumerate(parts):
            _, _, at, size, align = struct.unpack_from('>IIIII', whole, 8 + 20 * i)
            self.assertEqual(at % (1 << align), 0)
            self.assertEqual(whole[at:at + size], program)


if __name__ == '__main__':
    unittest.main()

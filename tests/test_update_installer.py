"""End-to-end Inno Setup smoke test for an ephemeral Windows runner."""
import ctypes
from ctypes import wintypes
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import winreg
import zipfile


KEY = (r'Software\Microsoft\Windows\CurrentVersion\Uninstall'
       r'\{B7B46C82-F7C6-49B5-83BB-CE2C9A6C902D}_is1')


def registration():
    try:
        key = winreg.OpenKey(winreg.HKEY_CURRENT_USER, KEY, 0,
                             winreg.KEY_READ | winreg.KEY_WOW64_64KEY)
    except FileNotFoundError:
        return None
    with key:
        return tuple(sorted(winreg.EnumValue(key, i)
                            for i in range(winreg.QueryInfoKey(key)[1])))


def user_path():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, 'Environment') as key:
            return winreg.QueryValueEx(key, 'Path')
    except FileNotFoundError:
        return None


def test(host, path_helper, root):
    repo = Path(__file__).resolve().parents[1]
    local = root / 'local'
    local.mkdir()
    env = dict(os.environ, LOCALAPPDATA=str(local))
    env.pop('PIERO_UPDATE_ANCHOR', None)

    def run(exe, *args, **options):
        return subprocess.run([str(exe), *args], env=env, timeout=90,
                              capture_output=True, check=True, **options)

    def build_setup(version, payload, output):
        output.mkdir()
        compiler = shutil.which('ISCC.exe')
        run(compiler, f'/DPackageDir={payload}', f'/DPieroVersion={version}',
            f'/DOutputPath={output}', str(repo / 'packaging' / 'piero.iss'))
        return output / 'piero-Setup-x64.exe'

    old_files = {'piero.exe': host.read_bytes(), 'piero-path.exe': path_helper.read_bytes(),
                 'LICENSE': b'original license', 'LICENSES/test.txt': b'license',
                 'languages/en.ini': b'English', 'languages/ja.ini': b'Japanese'}
    new_files = {**old_files, 'LICENSE': b'updated license'}
    next_files = {**old_files, 'LICENSE': b'second update'}
    for name, files in (('old', old_files), ('new', new_files), ('next', next_files)):
        for filename, data in files.items():
            dest = root / name / filename
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)

    old_setup = build_setup('1.0.0', root / 'old', root / 'old-setup')
    new_setup = build_setup('99.0.0', root / 'new', root / 'new-setup')
    next_setup = build_setup('99.0.1', root / 'next', root / 'next-setup')
    installed = root / 'installed'
    anchor = installed / 'piero.exe'
    silent = ('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
    before_path = user_path()
    run(old_setup, *silent, '/SP-', '/NOICONS', '/TASKS=addtopath', f'/DIR={installed}')
    original = registration()
    assert original is not None
    installed_path = user_path()
    assert installed_path != before_path
    user_file = installed / 'user-file.txt'
    user_file.write_bytes(b'user content')
    uninstaller = installed / 'unins000.exe'
    assert uninstaller.is_file()
    try:
        run(anchor, '--init')
        updates = local / 'piero' / 'updates'
        def prepare(version, files, installer):
            package = updates / f'v{version}-piero-windows-x64.zip'
            with zipfile.ZipFile(package, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
                for name, data in files.items():
                    archive.writestr(name, data)
            setup = updates / f'v{version}-piero-Setup-x64.exe'
            shutil.copyfile(installer, setup)

            def asset(path, name):
                data = path.read_bytes()
                return f'{name}\t{len(data)}\t{hashlib.sha256(data).hexdigest()}\n'

            manifest = root / f'manifest-{version}.txt'
            manifest.write_bytes((f'PIERO-UPDATE 1\n{version}\nwindows\tx64\t22000\n'
                                  + 'a' * 40 + '\n'
                                  + asset(package, 'piero-windows-x64.zip')
                                  + asset(setup, 'piero-Setup-x64.exe')).encode('ascii'))
            run(anchor, '--proof', f'v{version}', str(manifest))
            return setup

        setup = prepare('99.0.0', new_files, new_setup)
        setup.write_bytes(b'bytes outside the signed manifest')
        failed = subprocess.run([str(anchor), '--fixture-apply', 'v99.0.0', 'installer'],
                                env=env, capture_output=True, timeout=30)
        assert failed.returncode == 3
        assert b'original fixture' in run(anchor, '--forward').stdout
        assert not list(updates.glob('image-*'))
        shutil.copyfile(new_setup, setup)
        observed = root / 'setup-handle'
        started = subprocess.run(
            [str(anchor), '--fixture-apply', 'v99.0.0', 'installer'],
            env=dict(env, PIERO_FIXTURE_CRASH='installer-started',
                     PIERO_FIXTURE_OBSERVER_PID=str(os.getpid()),
                     PIERO_FIXTURE_OBSERVER_HANDLE=str(observed)),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=90)
        assert started.returncode == 77
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        handle = int(observed.read_text(encoding='ascii'))
        try:
            assert kernel.WaitForSingleObject(handle, 90000) == 0
        finally:
            kernel.CloseHandle(handle)
        assert b'original fixture' in run(anchor, '--forward').stdout

        crashed = subprocess.run(
            [str(anchor), '--fixture-apply', 'v99.0.0', 'installer'],
            env=dict(env, PIERO_FIXTURE_CRASH='installer-ended'),
            capture_output=True, timeout=90)
        assert crashed.returncode == 77, (crashed.stdout, crashed.stderr)
        assert b'original fixture' in run(anchor, '--forward').stdout
        restarted = root / 'restart'
        env['PIERO_FIXTURE_STARTED'] = str(restarted)
        run(anchor, '--fixture-apply', 'v99.0.0', 'installer-restart')
        assert int(restarted.read_text(encoding='ascii')) > 0
        assert b'forwarded fixture' in run(anchor, '--forward').stdout
        images = list(updates.glob('image-*'))
        assert len(images) == 3
        assert all((image / 'LICENSE').read_bytes() == b'updated license'
                   for image in images)
        prepare('99.0.1', next_files, next_setup)
        restarted.unlink()
        run(anchor, '--fixture-apply', 'v99.0.1', 'installer-restart')
        assert int(restarted.read_text(encoding='ascii')) > 0
        assert b'forwarded fixture' in run(anchor, '--forward').stdout
        assert sum((p / 'LICENSE').read_bytes() == b'second update'
                   for p in updates.glob('image-*') if (p / 'LICENSE').is_file()) == 1
        assert registration() == original
        assert user_path() == installed_path
        assert (installed / 'LICENSE').read_bytes() == b'original license'
    finally:
        run(uninstaller, *silent)
    assert registration() is None
    assert user_path() == before_path
    assert not anchor.exists()
    assert user_file.read_bytes() == b'user content'


if __name__ == '__main__':
    if os.environ.get('GITHUB_ACTIONS') != 'true' or registration() is not None:
        raise SystemExit('Use a clean disposable GitHub runner')
    fixture, helper = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='update-inno-', dir=fixture.parent) as work:
        try:
            test(fixture, helper, Path(work))
        except subprocess.CalledProcessError as exc:
            print(exc.stdout, exc.stderr, file=sys.stderr)
            raise

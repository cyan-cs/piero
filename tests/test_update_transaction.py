"""Exercise the native launch/rollback path without touching an installation."""
import ctypes
from ctypes import wintypes
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import zipfile


def test(host, scratch):
    root = Path(scratch)
    local = root / 'local'
    local.mkdir()
    done = root / 'done'
    env = dict(os.environ, LOCALAPPDATA=str(local), PIERO_FIXTURE_DONE=str(done))
    env.pop('PIERO_UPDATE_ANCHOR', None)

    def call(*args, **changed):
        return subprocess.run([str(host), *args], env=dict(env, **changed),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              check=True, timeout=35, text=True).stdout

    call('--init')
    updates = local / 'piero' / 'updates'
    user_state = {updates.parent / n: n.encode() for n in
                  ('config.ini', 'draft.fixture', 'recovery.fixture')}
    for path, content in user_state.items():
        path.write_bytes(content)

    def latest(pattern, size):
        candidates = []
        for file in updates.iterdir():
            if not re.fullmatch(pattern, file.name):
                continue
            header, sep, body = file.read_bytes().partition(b'\n--\n')
            seq = re.search(rb'\nseq (\d+)', header)
            if sep and seq and len(body) == size:
                candidates.append((int(seq[1]), body))
        return max(candidates, default=(0, b''))

    def record():
        seq, body = latest(r'[0-9a-f]{48}\.[01]', 110)
        return seq, body[:64].split(b'\0')[0]

    def status():
        return latest(r'[0-9a-f]{48}\.result\.[01]', 1)[1]

    def prepare(tag):
        zipname = 'piero-windows-x64.zip'
        package = updates / f'{tag}-{zipname}'
        with zipfile.ZipFile(package, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
            archive.write(host, 'piero.exe')
            archive.writestr('piero-path.exe', b'helper')
            archive.writestr('LICENSE', b'license')
            archive.writestr('LICENSES/lib.txt', b'licence')
            archive.writestr('languages/en.ini', b'English')
            archive.writestr('languages/ja.ini', b'Japanese')
        raw = package.read_bytes()
        proof = root / f'{tag}.txt'
        proof.write_bytes((
            f'PIERO-UPDATE 1\n{tag[1:]}\nwindows\tx64\t22000\n'
            f'{"a"*40}\n{zipname}\t{len(raw)}\t{hashlib.sha256(raw).hexdigest()}\n'
            f'piero-Setup-x64.exe\t1\t{"0"*64}\n'
        ).encode('ascii'))
        call('--proof', tag, str(proof))
        return package

    def wait_for_marker(marker):
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            try:
                result = marker.read_text(encoding='ascii').strip()
            except OSError:
                result = ''
            if result:
                return int(result)
            time.sleep(0.05)
        raise AssertionError(f'{marker.name} was not written: {record()}')

    def schedule(tag, mode, expected=0, **changed):
        done.unlink(missing_ok=True)
        call('--schedule', tag, mode, **changed)
        result = wait_for_marker(done)
        assert result == expected, (result, record())

    def restart(tag, expected, child_exit, delay=0, **changed):
        observed = root / 'restart-handle'
        ready = root / 'restart-ready'
        observed.unlink(missing_ok=True)
        ready.unlink(missing_ok=True)
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        kernel.GetExitCodeProcess.argtypes = [
            wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
        kernel.GetProcessTimes.argtypes = [wintypes.HANDLE] + [
            ctypes.POINTER(wintypes.FILETIME)] * 4
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        kernel.GetProcessId.argtypes = [wintypes.HANDLE]
        kernel.GetProcessId.restype = wintypes.DWORD
        kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        kernel.OpenProcess.restype = wintypes.HANDLE
        kernel.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
        handle = None
        try:
            schedule(tag, 'restart', expected, PIERO_FIXTURE_RESTART_DELAY=str(delay),
                     PIERO_FIXTURE_OBSERVER_PID=str(os.getpid()),
                     PIERO_FIXTURE_OBSERVER_HANDLE=str(observed),
                     PIERO_FIXTURE_READY=str(ready), **changed)
            handle = int(observed.read_text(encoding='ascii'))
            # A failed restart must have been reaped before apply returned.
            wait = 0 if expected else 5000
            assert kernel.WaitForSingleObject(handle, wait) == 0, tag
            code = wintypes.DWORD()
            assert kernel.GetExitCodeProcess(handle, ctypes.byref(code))
            assert code.value == child_exit, (tag, code.value)
            times = [wintypes.FILETIME() for _ in range(4)]
            assert kernel.GetProcessTimes(handle, *(ctypes.byref(t) for t in times))
            created, ended = ((t.dwHighDateTime << 32) | t.dwLowDateTime
                              for t in times[:2])
            elapsed = (ended - created) // 10000
            assert elapsed >= delay, (tag, elapsed)
            assert ready.exists() == (expected == 0), tag
            ready_ms = ((ready.stat().st_mtime_ns // 100
                         + 116444736000000000 - created) // 10000
                        if ready.exists() else 'missing')
            print(f'{tag} restart: launch=0 ms, ready={ready_ms}, '
                  f'exit={elapsed} ms, child={code.value}, apply={expected}')
        finally:
            if handle is None and observed.exists():
                handle = int(observed.read_text(encoding='ascii'))
            if handle:
                # Keep the observed handle open so its PID cannot be reused.
                if kernel.WaitForSingleObject(handle, 0) == 258:
                    owned = kernel.OpenProcess(1, False, kernel.GetProcessId(handle))
                    if owned:
                        kernel.TerminateProcess(owned, 3)
                        kernel.WaitForSingleObject(handle, 5000)
                        kernel.CloseHandle(owned)
                kernel.CloseHandle(handle)

    def interrupt(phase, *args, **changed):
        process = subprocess.run([str(host), *args],
                                 env=dict(env, PIERO_FIXTURE_CRASH=phase, **changed),
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                 timeout=20)
        assert process.returncode == 77, (phase, process.returncode)

    downloaded = updates / 'v98.0.0-piero-windows-x64.zip'
    interrupt('before-download-publish', '--fixture-download')
    assert not downloaded.exists()
    interrupt('after-download-publish', '--fixture-download')
    assert downloaded.read_bytes() == b'abc'

    before = time.monotonic()
    prepare('v99.0.0')
    assert 'original fixture' in call('--forward')
    schedule('v99.0.0', 'exit')
    assert record() == (1, b'v99.0.0'), record()
    assert status() == b'\2', status()
    forwarded = call('--forward')
    assert 'forwarded fixture' in forwarded, forwarded
    print(f'Isolated package handoff fixture: {time.monotonic() - before:.3f}s')

    prepare('v99.0.1')
    schedule('v99.0.1', 'exit', 3, PIERO_FIXTURE_BAD_PROBE='1')
    assert record() == (1, b'v99.0.0'), record()
    assert status() == b'\3', status()
    restart('v99.0.1', 3, 3, delay=1850, PIERO_FIXTURE_BAD_RESTART='1')
    assert record() == (3, b'v99.0.0'), record()
    assert status() == b'\4', status()
    forwarded = call('--forward')
    assert 'forwarded fixture' in forwarded, forwarded
    prepare('v99.0.2')
    for phase in ('before-prepare', 'after-prepare', 'before-verify',
                  'after-signature', 'after-hash', 'during-extract',
                  'before-activate'):
        interrupt(phase, '--fixture-apply', 'v99.0.2', 'exit')
        assert record() == (3, b'v99.0.0'), (phase, record())
        assert 'forwarded fixture' in call('--forward'), phase
    assert status() == b'\1', status()

    for seq, phase in enumerate(('after-activate', 'after-result',
                                 'before-restart', 'after-restart'), 4):
        tag = f'v99.0.{seq}'
        prepare(tag)
        interrupt(phase, '--fixture-apply', tag, 'restart')
        assert record() == (seq, tag.encode()), (phase, record())
        assert 'forwarded fixture' in call('--forward'), phase

    for phase in ('before-recover', 'after-recover'):
        interrupt(phase, '--forward')
        assert record() == (7, b'v99.0.7'), (phase, record())
        assert 'forwarded fixture' in call('--forward'), phase

    for seq, phase in ((8, 'before-rollback'), (10, 'after-rollback')):
        tag = f'v99.0.{seq}'
        prepare(tag)
        interrupt(phase, '--fixture-apply', tag, 'restart',
                  PIERO_FIXTURE_BAD_RESTART='1')
        expected = (seq, tag.encode()) if seq == 8 else (seq, b'v99.0.8')
        assert record() == expected, (phase, record())
        assert 'forwarded fixture' in call('--forward'), phase

    wrong_hash = prepare('v99.0.11')
    data = wrong_hash.read_bytes()
    wrong_hash.write_bytes(bytes([data[0] ^ 1]) + data[1:])
    schedule('v99.0.11', 'exit', 3)
    assert record() == (10, b'v99.0.8'), record()
    prior = updates / 'v99.0.8-piero-windows-x64.zip'
    offline = prior.rename(prior.with_suffix('.offline'))
    assert 'original fixture' in call('--forward')
    offline.rename(prior)

    def selected_image():
        _, body = latest(r'[0-9a-f]{48}\.[01]', 110)
        return updates / body[64:].decode('utf-16-le').rstrip('\0')

    images = {}
    for version in (12, 13, 14, 15):
        tag = f'v99.0.{version}'
        prepare(tag)
        schedule(tag, 'exit')
        images[version] = selected_image()
        if version == 14:
            (images[13] / 'user-added.txt').write_bytes(b'keep')
    assert not any(p.is_file() for p in images[12].rglob('*'))
    assert (images[13] / 'piero.exe').is_file()
    assert (images[13] / 'user-added.txt').read_bytes() == b'keep'

    prepare('v99.0.16')
    interrupt('during-prune', '--fixture-apply', 'v99.0.16', 'exit')
    assert record()[1] == b'v99.0.16'
    assert (images[15] / 'piero.exe').is_file()
    assert 'forwarded fixture' in call('--forward')

    active = [p for p in updates.iterdir()
              if re.fullmatch(r'[0-9a-f]{48}\.[01]', p.name)]
    newest = next(p for p in active if b'v99.0.16\0' in p.read_bytes())
    raw = newest.read_bytes()
    newest.write_bytes(raw[:-1])
    assert record()[1] == b'v99.0.15'
    assert 'forwarded fixture' in call('--forward')
    newest.write_bytes(raw)

    prepare('v99.0.17')
    for mode, args in (('shared', ['--fixture-apply', 'v99.0.17', 'exit']),
                       ('exclusive', ['--forward'])):
        with subprocess.Popen([str(host), '--fixture-lock', mode], env=env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as holder:
            try:
                assert holder.stdout.readline().strip() == b'locked'
                stopped = subprocess.run([str(host), *args], env=env,
                                         capture_output=True, timeout=15)
                assert stopped.returncode == 3, stopped
                assert record()[1] == b'v99.0.16'
            finally:
                holder.communicate(input=b'\n', timeout=10)
        assert holder.returncode == 0

    for path, content in user_state.items():
        assert path.read_bytes() == content, path

    config = updates.parent / 'config.ini'
    config.write_bytes(b'[meta]\nschema_version = 1\n')
    schedule('v99.0.17', 'restart', 3, PIERO_FIXTURE_MIGRATE=str(config))
    assert record()[1] == b'v99.0.16'
    migrated = config.read_bytes()
    assert b'schema_version = 2\n' in migrated and b'value = retained\n' in migrated
    call('--fixture-legacy-config', str(config))
    assert config.read_bytes() == migrated

    prepare('v99.0.18')
    restart('v99.0.18', 0, 0, delay=1850)
    assert record()[1] == b'v99.0.18' and status() == b'\2'
    prepare('v99.0.19')
    restart('v99.0.19', 3, 3, PIERO_FIXTURE_NO_READY='1')
    assert record()[1] == b'v99.0.18' and status() == b'\4'
    prepare('v99.0.20')
    restart('v99.0.20', 3, 0, PIERO_FIXTURE_EXIT_WITHOUT_READY='1')
    assert record()[1] == b'v99.0.18' and status() == b'\4'


if __name__ == '__main__':
    executable = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix='update-transaction-', dir=executable.parent) as tmp:
        test(executable, tmp)

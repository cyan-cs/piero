"""Use real signatures, the download worker, and native activation in a sandbox."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import release_windows as release


def run(*args, env=None, data=None, expected=0):
    result = subprocess.run(args, env=env, input=data, capture_output=True, timeout=35)
    if result.returncode != expected:
        raise RuntimeError(f'{args[0]}: exit {result.returncode}, expected {expected}\n'
                           f'{result.stderr.decode(errors="replace")}')
    return result.stdout


def sign(root, manifest, signature, backend):
    if backend == 'pwsh':
        command = (
            '$key=[Security.Cryptography.ECDsa]::Create('
            '[Security.Cryptography.ECCurve+NamedCurves]::nistP256);'
            '$point=$key.ExportParameters($false);'
            '[Convert]::ToBase64String($key.ExportPkcs8PrivateKey());'
            '([Convert]::ToHexString($point.Q.X)+[Convert]::ToHexString($point.Q.Y)).ToLowerInvariant();'
            '$key.Dispose()'
        )
        secret, pin = run(backend, '-NoProfile', '-NonInteractive', '-Command',
                          command).decode().splitlines()
        script = root / 'tools' / 'sign_update.ps1'
        script.parent.mkdir()
        shutil.copyfile(Path(release.__file__).with_name(script.name), script)
        pins = root / 'packaging' / 'update-keys.txt'
        pins.parent.mkdir()
        pins.write_text(pin + '\n', encoding='ascii')
        run(backend, '-NoProfile', '-NonInteractive', '-File', str(script),
            str(manifest), str(signature),
            env=dict(os.environ, PIERO_UPDATE_SIGNING_KEY=secret))
        return pin

    key = run(backend, 'genpkey', '-algorithm', 'EC', '-pkeyopt', 'ec_paramgen_curve:P-256')
    public = run(backend, 'pkey', '-pubout', '-outform', 'DER', data=key)
    # The ephemeral private key never enters the workspace, process arguments, or logs.
    with tempfile.TemporaryDirectory(prefix='piero-e2e-key-') as temp:
        private = Path(temp) / 'test.pem'
        private.write_bytes(key)
        der = run(backend, 'dgst', '-sha256', '-sign', str(private), str(manifest))
    assert der[0] == 48 and der[1] == len(der) - 2
    raw = b''
    pos = 2
    for _ in range(2):
        assert der[pos] == 2
        size = der[pos + 1]
        raw += int.from_bytes(der[pos+2:pos+2+size], 'big').to_bytes(32, 'big')
        pos += 2 + size
    assert pos == len(der)
    signature.write_bytes(raw)
    return public[-64:].hex()


def test(worker, host, backend, root):
    local = root / 'local'
    local.mkdir()
    env = dict(os.environ, LOCALAPPDATA=str(local))
    env.pop('PIERO_UPDATE_ANCHOR', None)
    run(str(host), '--init', env=env)
    state = local / 'piero'
    package = root / release.ASSET_NAMES[0]
    with zipfile.ZipFile(package, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(host, 'piero.exe')
        for name in ('piero-path.exe', 'LICENSE', 'LICENSES/test.txt',
                     'languages/en.ini', 'languages/ja.ini'):
            archive.writestr(name, name.encode())
    (root / release.ASSET_NAMES[1]).write_bytes(b'unused installer fixture')
    manifest, signature = root / 'piero-update-v1.txt', root / 'piero-update-v1.sig'
    signed = release.update_manifest('a' * 40, '99.2.0', root)
    manifest.write_bytes(signed)
    env['PIERO_FIXTURE_PIN'] = sign(root, manifest, signature, backend)
    cached = state / 'updates' / f'v99.2.0-{package.name}'

    manifest.write_bytes(signed.replace(b'a' * 40, b'b' * 40))
    run(str(worker), str(root), str(state), 'reject', env=env)
    assert not cached.exists()
    manifest.write_bytes(signed)
    data = package.read_bytes()
    package.write_bytes(bytes([data[0] ^ 1]) + data[1:])
    run(str(worker), str(root), str(state), 'reject', env=env)
    assert not cached.exists()
    package.write_bytes(data)
    run(str(worker), str(root), str(state), 'ok', env=env)
    assert cached.read_bytes() == data
    run(str(host), '--fixture-apply', 'v99.2.0', 'exit', env=env)
    assert b'forwarded fixture' in run(str(host), '--forward', env=env)
    assert len(list((state / 'updates').glob('image-*/piero.exe'))) == 1
    print('Signed manifest and ZIP passed native download and activation. Modified inputs were rejected.')


if __name__ == '__main__':
    worker, host = (Path(arg).resolve(strict=True) for arg in sys.argv[1:3])
    backend = sys.argv[3] if len(sys.argv) == 4 else 'pwsh'
    with tempfile.TemporaryDirectory(prefix='update-signed-e2e-', dir=host.parent) as scratch:
        test(worker, host, backend, Path(scratch))

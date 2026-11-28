"""Gate publication of verified Windows packages on a main push."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

from build_version import VERSION, valid

BASE_VERSION = '0.0.3-dev'
ASSET_NAMES = ('piero-windows-x64.zip', 'piero-Setup-x64.exe')
VERSION_SETTING = re.compile(
    r'^set\(PIERO_VERSION "([^"]+)" CACHE STRING "piero version \(SemVer\)"\)$',
    re.MULTILINE)
CI_REPORTS = ('clang-Debug', 'clang-Release', 'msvc-Debug', 'msvc-Release',
              'sanitizer-Debug')


def version_key(version):
    match = VERSION.fullmatch(version)
    if not match:
        raise ValueError(f'Invalid SemVer: {version!r}')
    _, _, prerelease = version.partition('+')[0].partition('-')
    identifiers = tuple((0, int(part)) if part.isdigit() else (1, part)
                        for part in prerelease.split('.')) if prerelease else ()
    return tuple(map(int, match.groups())), not prerelease, identifiers


def is_candidate(version, tags, releases):
    key = version_key(version)
    published = [version_key(BASE_VERSION)]
    for tag in tags:
        value = tag.removeprefix('v')
        if VERSION.fullmatch(value):
            published.append(version_key(value))
    for release in releases:
        existing = version_key(release['tag_name'].removeprefix('v'))
        if existing == key:
            return False
        if not release['draft']:
            published.append(existing)
    return key > max(published)


def command(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE,
                          encoding='utf-8', timeout=300).stdout


def api(path, *args):
    return json.loads(command('gh', 'api', f'repos/{os.environ["GITHUB_REPOSITORY"]}/{path}', *args))


def request():
    sha = os.environ['GITHUB_SHA']
    if (os.environ['GITHUB_EVENT_NAME'] != 'push' or
            os.environ['GITHUB_REF'] != 'refs/heads/main' or
            not re.fullmatch(r'[0-9a-f]{40}', sha) or
            command('git', 'rev-parse', 'HEAD').strip() != sha):
        raise ValueError('Publication requires the exact commit of a main push')
    versions = VERSION_SETTING.findall(Path('cmake/product.cmake').read_text(encoding='utf-8'))
    if len(versions) != 1 or not valid(versions[0]):
        raise ValueError('Expected one supported PIERO_VERSION in cmake/product.cmake')
    return sha, versions[0]


def eligible(sha, version):
    branch = api('git/ref/heads/main')
    if branch['ref'] != 'refs/heads/main' or branch['object']['type'] != 'commit':
        raise ValueError('Could not verify the main branch')
    if branch['object']['sha'] != sha:
        print('A newer main push has superseded this run')
        return False
    tags = api('tags?per_page=100', '--paginate', '--slurp')
    releases = api('releases?per_page=100', '--paginate', '--slurp')
    return is_candidate(version, (item['name'] for page in tags for item in page),
                        (item for page in releases for item in page))


def check_reports(directory, attempt):
    for name in CI_REPORTS:
        report = json.loads((directory / f'tests-{name}-{attempt}' / 'ci-results.json')
                            .read_text(encoding='utf-8'))
        tests = report['tests']
        if (report['schema'] != 1 or report['report_status'] != 'COMPLETE' or
                not tests or any(test['status'] != 'PASS' for test in tests) or
                report['counts'] != {'PASS': len(tests), 'FAIL': 0, 'SKIP': 0, 'NOT RUN': 0}):
            raise ValueError(f'Not all required tests were verified in {name}')


def package_digest(directory):
    digest = hashlib.sha256()
    for name in ASSET_NAMES:
        path = directory / name
        if path.stat().st_size == 0:
            raise ValueError(f'Empty release asset: {name}')
        with path.open('rb') as asset:
            digest.update(hashlib.file_digest(asset, 'sha256').digest())
    return digest.hexdigest()


def publish(sha, version, package, expected_digest):
    digest = package_digest(package)
    if digest != expected_digest:
        raise ValueError('Package hash does not match the verified build')
    if os.environ.get('PIERO_RELEASE_APPROVAL') != f'{sha}:{digest}':
        raise ValueError('Release qualification is missing for this commit and package')
    if not eligible(sha, version):
        print('No new release to publish')
        return
    tag = f'v{version}'
    # The create-only API rejects a tag claimed by another publisher.
    ref = api('git/refs', '--method', 'POST', '-f', f'ref=refs/tags/{tag}', '-f', f'sha={sha}')
    if (ref['ref'] != f'refs/tags/{tag}' or ref['object']['type'] != 'commit' or
            ref['object']['sha'] != sha):
        raise ValueError('GitHub did not confirm the new release tag')
    flags = ('--prerelease', '--latest=false') if not version_key(version)[1] else ()
    print(command('gh', 'release', 'create', tag,
                  *(str(package / name) for name in ASSET_NAMES), '--verify-tag',
                  '--repo', os.environ['GITHUB_REPOSITORY'], '--generate-notes',
                  '--title', tag, *flags).strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    modes.add_parser('plan')
    reports = modes.add_parser('check-reports')
    reports.add_argument('directory', type=Path)
    package = modes.add_parser('digest')
    package.add_argument('package', type=Path)
    release = modes.add_parser('publish')
    release.add_argument('package', type=Path)
    release.add_argument('expected_digest')
    args = parser.parse_args()
    if args.mode == 'check-reports':
        check_reports(args.directory, os.environ['GITHUB_RUN_ATTEMPT'])
    elif args.mode == 'digest':
        print(package_digest(args.package))
    else:
        sha, version = request()
        if args.mode == 'plan':
            if eligible(sha, version):
                with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output:
                    print(f'version={version}', file=output)
            else:
                print('No new release candidate')
        else:
            publish(sha, version, args.package, args.expected_digest)


if __name__ == '__main__':
    main()

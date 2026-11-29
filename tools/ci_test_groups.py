"""Record CTest registration and reconcile every Windows CI group."""
import argparse
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import re
import subprocess

GROUPS = ('core', 'integration', 'mutation-a', 'mutation-b', 'mutation-state', 'crash-recovery')
CONFIGURATIONS = ('clang-Debug', 'clang-Release', 'msvc-Debug', 'msvc-Release',
                  'sanitizer-Debug')
LABEL_PREFIX = 'ci-group-'


def classify(registration):
    if registration['kind'] != 'ctestInfo' or registration['version']['major'] != 1:
        raise ValueError('Unsupported CTest inventory')
    tests = {}
    dependencies = {}
    fixtures = defaultdict(set)
    for test in registration['tests']:
        name = test['name']
        props = {prop['name']: prop['value'] for prop in test['properties']}
        labels = props.get('LABELS', [])
        groups = [label.removeprefix(LABEL_PREFIX) for label in labels
                  if label.startswith(LABEL_PREFIX)]
        if name in tests or len(groups) != 1 or groups[0] not in GROUPS:
            raise ValueError(f'{name}: missing, duplicate or unknown CI group {groups}')
        optional = 'ci-host-optional' in labels
        if optional and groups[0] == 'crash-recovery':
            raise ValueError(f'{name}: crash recovery is required')
        if optional and props.get('SKIP_RETURN_CODE') != 77:
            raise ValueError(f'{name}: optional test lacks its prerequisite skip code')
        tests[name] = {'group': groups[0], 'optional': optional}
        dependencies[name] = props.get('DEPENDS', [])
        for key in ('FIXTURES_SETUP', 'FIXTURES_REQUIRED', 'FIXTURES_CLEANUP'):
            for fixture in props.get(key, []):
                fixtures[fixture].add(groups[0])
    if {test['group'] for test in tests.values()} != set(GROUPS):
        raise ValueError('At least one CI test group is empty')
    for name, depends in dependencies.items():
        for other in depends:
            if other not in tests or tests[name]['group'] != tests[other]['group']:
                raise ValueError(f'{name}: missing or cross-group dependency {other}')
    for name, groups in fixtures.items():
        if len(groups) != 1:
            raise ValueError(f'{name}: fixture spans CI groups')
    return tests


def write_inventory(build, group):
    raw = subprocess.run(['ctest', '--test-dir', str(build), '--show-only=json-v1'],
                         stdout=subprocess.PIPE, check=True, encoding='utf-8').stdout
    tests = classify(json.loads(raw))
    cache = dict(re.findall(r'^([^:#/=\r\n]+):[^=\r\n]+=(.*)$',
                            (build / 'CMakeCache.txt').read_text(encoding='utf-8'), re.M))
    compiler = Path(cache['CMAKE_C_COMPILER']).name.lower()
    configuration = cache['CMAKE_BUILD_TYPE']
    sanitize = cache['WF_SANITIZE'].upper()
    instrumented = sanitize in ('ON', 'TRUE')
    if (compiler not in ('clang-cl.exe', 'cl.exe') or configuration not in ('Debug', 'Release')
            or sanitize not in ('ON', 'OFF', 'TRUE', 'FALSE') or cache['BUILD_TESTING'] != 'ON'
            or cache['WF_ANALYZE'].upper() not in ('OFF', 'FALSE')
            or (instrumented and (compiler != 'clang-cl.exe' or configuration != 'Debug'))):
        raise ValueError('Unexpected compiler or build configuration in CI inventory')
    toolchain = 'sanitizer' if instrumented else 'clang' if compiler == 'clang-cl.exe' else 'msvc'
    record = dict(configuration=f'{toolchain}-{configuration}', group=group,
                  commit=os.environ.get('GITHUB_SHA', ''), tests=tests)
    (build / 'test-inventory.json').write_text(json.dumps(record, sort_keys=True) + '\n',
                                             encoding='utf-8')
    print(f'CTest inventory: {len(tests)} registered, '
          f'{sum(t["group"] == group for t in tests.values())} selected for {group}')


def check_group(report, tests, group):
    if report['schema'] != 1 or report['report_status'] != 'COMPLETE':
        raise ValueError('Incomplete CTest report')
    expected = {name for name, info in tests.items() if info['group'] == group}
    rows = report['tests']
    actual = {row['name'] for row in rows}
    if not expected or len(actual) != len(rows) or actual != expected:
        raise ValueError(f'Empty, missing, duplicate or unexpected tests '
                         f'(missing={sorted(expected - actual)}, extra={sorted(actual - expected)})')
    counts = Counter(row['status'] for row in rows)
    if {status: counts[status] for status in ('PASS', 'FAIL', 'SKIP', 'NOT RUN')} != report['counts']:
        raise ValueError('Inconsistent CTest result counts')
    skipped = []
    for row in rows:
        name, status = row['name'], row['status']
        if status == 'SKIP' and group != 'crash-recovery' and tests[name]['optional']:
            skipped.append(name)
        elif status != 'PASS':
            raise ValueError(f'{name}: required result is {status}')
    return skipped


def reconcile(directory, attempt, commit):
    expected = {f'tests-{configuration}-{group}-{attempt}'
                for configuration in CONFIGURATIONS for group in GROUPS}
    actual = {entry.name for entry in directory.iterdir() if entry.is_dir()}
    if actual != expected:
        raise ValueError(f'Unexpected artifact set '
                         f'(missing={sorted(expected - actual)}, extra={sorted(actual - expected)})')
    all_passed = True
    for configuration in CONFIGURATIONS:
        reference = None
        for group in GROUPS:
            artifact = f'tests-{configuration}-{group}-{attempt}'
            folder = directory / artifact
            try:
                inventory = json.loads((folder / 'test-inventory.json').read_text(encoding='utf-8'))
                report = json.loads((folder / 'ci-results.json').read_text(encoding='utf-8'))
                if (inventory['configuration'], inventory['group'], inventory['commit']) != (
                        configuration, group, commit):
                    raise ValueError('Unexpected configuration, group or commit')
                tests = inventory['tests']
                if reference is None:
                    reference = tests
                if tests != reference:
                    raise ValueError('CTest registration differs between runners')
                if {info['group'] for info in tests.values()} != set(GROUPS):
                    raise ValueError('Incomplete group inventory')
                skipped = check_group(report, tests, group)
            except (OSError, KeyError, TypeError, ValueError) as error:
                raise ValueError(f'{artifact}: {error}') from error
            all_passed &= not skipped
            print(f'{configuration}/{group}: {len(report["tests"])} results'
                  + (f', hosted prerequisite SKIP: {", ".join(sorted(skipped))}' if skipped else ''))
    return all_passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    inventory = modes.add_parser('inventory')
    inventory.add_argument('build', type=Path)
    inventory.add_argument('group', choices=GROUPS)
    aggregate = modes.add_parser('aggregate')
    aggregate.add_argument('artifacts', type=Path)
    args = parser.parse_args()
    if args.mode == 'inventory':
        write_inventory(args.build, args.group)
    else:
        all_passed = reconcile(args.artifacts, os.environ['GITHUB_RUN_ATTEMPT'], os.environ['GITHUB_SHA'])
        with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output:
            print(f'all_passed={str(all_passed).lower()}', file=output)


if __name__ == '__main__':
    main()

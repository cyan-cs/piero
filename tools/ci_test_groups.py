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
WINDOWS_JOBS = {f'{config} / {group}': (config, group)
                for config in CONFIGURATIONS for group in GROUPS}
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
                  commit=os.environ.get('GITHUB_SHA', ''),
                  run_id=os.environ.get('GITHUB_RUN_ID', ''),
                  attempt=os.environ.get('GITHUB_RUN_ATTEMPT', ''), tests=tests)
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


def artifact_name(job, attempt):
    config, group = WINDOWS_JOBS[job]
    return f'tests-{config}-{group}-{attempt}'


def github_items(endpoint, key):
    pages = subprocess.run(['gh', 'api', '--paginate', '--slurp', f'{endpoint}?per_page=100'],
                           capture_output=True, encoding='utf-8', timeout=60)
    if pages.returncode:
        raise ValueError(f'{endpoint}: GitHub API request failed: {pages.stderr.strip()}')
    data = json.loads(pages.stdout)
    items = [item for page in data for item in page[key]]
    if not data or len(items) != data[0]['total_count']:
        raise ValueError(f'{endpoint}: GitHub API returned an incomplete {key} list')
    return items


def select_artifacts(repository, run_id, current_attempt, head_shas):
    run = f'repos/{repository}/actions/runs/{run_id}'
    latest = {}
    produced_names = set()
    for attempt in range(1, current_attempt + 1):
        seen = set()
        for job in github_items(f'{run}/attempts/{attempt}/jobs', 'jobs'):
            name = job['name']
            # The reusable update validation workflow has its own required gate.
            if name.startswith('update_required / '):
                continue
            # Validation reserves "build / group" display names for the Windows matrix.
            if ' / ' not in name:
                continue
            if name not in WINDOWS_JOBS:
                raise ValueError(f'Attempt {attempt}: unexpected Windows job {name}')
            if name in seen:
                raise ValueError(f'Attempt {attempt}: duplicate Windows job {name}')
            if job['run_id'] != run_id or job['head_sha'] not in head_shas:
                raise ValueError(f'Attempt {attempt}: {name}: unexpected job run ID or SHA')
            seen.add(name)
            produced_names.add(artifact_name(name, attempt))
            latest[name] = attempt, job

    missing = WINDOWS_JOBS.keys() - latest.keys()
    if missing:
        raise ValueError(f'Missing Windows jobs in run {run_id}: {sorted(missing)}')
    attempts = {}
    for name, (attempt, job) in latest.items():
        if (job['status'], job['conclusion']) != ('completed', 'success'):
            raise ValueError(f'{name}: latest job (attempt {attempt}) has '
                             f'status={job["status"]}, conclusion={job["conclusion"]}')
        attempts[name] = attempt

    artifacts = {}
    ids = set()
    for artifact in github_items(f'{run}/artifacts', 'artifacts'):
        name = artifact['name']
        if not name.startswith('tests-'):
            continue
        if name not in produced_names:
            raise ValueError(f'Unexpected Windows test artifact {name}')
        artifact_id = artifact['id']
        if type(artifact_id) is not int or artifact_id <= 0:
            raise ValueError(f'{name}: invalid artifact ID')
        if name in artifacts or artifact_id in ids:
            raise ValueError(f'{name}: duplicate Windows test artifact name or ID')
        origin = artifact['workflow_run']
        if origin['id'] != run_id or origin['head_sha'] not in head_shas:
            raise ValueError(f'{name}: unexpected artifact run ID or SHA')
        artifacts[name] = artifact
        ids.add(artifact_id)

    names = [artifact_name(job, attempt) for job, attempt in attempts.items()]
    missing = [name for name in names if name not in artifacts or artifacts[name]['expired'] is not False]
    if missing:
        raise ValueError(f'Latest Windows artifacts missing or expired: {sorted(missing)}')
    selected = []
    for name in names:
        artifact = artifacts[name]
        if not re.fullmatch(r'sha256:[0-9a-f]{64}', artifact.get('digest') or ''):
            raise ValueError(f'{name}: latest artifact is missing a valid SHA-256 digest')
        selected.append(artifact['id'])
    return attempts, selected


def reconcile(directory, attempts, commit, run_id):
    if attempts.keys() != WINDOWS_JOBS.keys():
        raise ValueError('Selected attempts do not cover the Windows test matrix')
    expected = {artifact_name(job, attempt) for job, attempt in attempts.items()}
    if not directory.is_dir():
        raise ValueError(f'CI reports directory is missing: {directory} (expected {len(expected)} artifacts)')
    actual = {entry.name for entry in directory.iterdir()}
    if actual != expected:
        raise ValueError(f'Unexpected artifact set '
                         f'(missing={sorted(expected - actual)}, extra={sorted(actual - expected)})')
    for configuration in CONFIGURATIONS:
        reference = None
        for group in GROUPS:
            job = f'{configuration} / {group}'
            attempt = attempts[job]
            artifact = artifact_name(job, attempt)
            folder = directory / artifact
            try:
                inventory = json.loads((folder / 'test-inventory.json').read_text(encoding='utf-8'))
                report = json.loads((folder / 'ci-results.json').read_text(encoding='utf-8'))
                if (inventory['configuration'], inventory['group'], inventory['commit']) != (
                        configuration, group, commit):
                    raise ValueError('Unexpected configuration, group or commit')
                if (inventory['run_id'], inventory['attempt']) != (str(run_id), str(attempt)):
                    raise ValueError('Unexpected run ID or attempt in test inventory')
                tests = inventory['tests']
                if reference is None:
                    reference = tests
                if tests != reference:
                    raise ValueError('CTest registration differs between runners')
                if {info['group'] for info in tests.values()} != set(GROUPS):
                    raise ValueError('Incomplete group inventory')
                skipped = check_group(report, tests, group)
            except (OSError, AttributeError, KeyError, TypeError, ValueError) as error:
                raise ValueError(f'{artifact}: {error}') from error
            print(f'{configuration}/{group}: {len(report["tests"])} results'
                  + (f', hosted prerequisite SKIP: {", ".join(sorted(skipped))}' if skipped else ''))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    inventory = modes.add_parser('inventory')
    inventory.add_argument('build', type=Path)
    inventory.add_argument('group', choices=GROUPS)
    select = modes.add_parser('select-artifacts')
    select.add_argument('attempts', type=Path)
    aggregate = modes.add_parser('aggregate')
    aggregate.add_argument('artifacts', type=Path)
    aggregate.add_argument('attempts', type=Path)
    args = parser.parse_args()
    if args.mode == 'inventory':
        write_inventory(args.build, args.group)
        return

    try:
        run_id = int(os.environ['GITHUB_RUN_ID'])
        commit = os.environ['GITHUB_SHA']
        if args.mode == 'select-artifacts':
            # REST metadata can use the PR head SHA, while CTest ran on the merge SHA.
            head_shas = {commit, os.environ.get('PR_HEAD_SHA')} - {None, ''}
            attempts, ids = select_artifacts(os.environ['GITHUB_REPOSITORY'], run_id,
                                             int(os.environ['GITHUB_RUN_ATTEMPT']), head_shas)
            args.attempts.parent.mkdir(parents=True, exist_ok=True)
            args.attempts.write_text(json.dumps(attempts) + '\n', encoding='utf-8')
            with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output:
                output.write(f'artifact_ids={",".join(map(str, ids))}\n')
        else:
            attempts = json.loads(args.attempts.read_text(encoding='utf-8'))
            reconcile(args.artifacts, attempts, commit, run_id)
    except (OSError, KeyError, ValueError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()

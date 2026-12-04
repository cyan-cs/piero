"""Check Windows CI coverage without invoking a hosted runner."""
import copy
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
from subprocess import CompletedProcess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import ci_test_groups as groups


def sample_inventory():
    return {'kind': 'ctestInfo', 'version': {'major': 1}, 'tests': [
        {'name': group, 'properties': [
            {'name': 'LABELS', 'value': ['non-destructive', f'ci-group-{group}']}]}
        for group in groups.GROUPS]}


def report(*rows):
    return dict(schema=1, report_status='COMPLETE',
                counts={status: sum(actual == status for _, actual in rows)
                        for status in ('PASS', 'FAIL', 'SKIP', 'NOT RUN')},
                tests=[dict(name=name, status=status) for name, status in rows])


def write_reports(root, attempts, tests):
    for job, attempt in attempts.items():
        config, group = groups.WINDOWS_JOBS[job]
        folder = root / groups.artifact_name(job, attempt)
        folder.mkdir()
        record = dict(configuration=config, group=group, commit='commit', run_id='42',
                      attempt=str(attempt), tests=tests)
        (folder / 'test-inventory.json').write_text(json.dumps(record), encoding='utf-8')
        (folder / 'ci-results.json').write_text(
            json.dumps(report((group, 'PASS'))), encoding='utf-8')


class TestGroups(unittest.TestCase):
    def test_all_groups_are_required_and_labels_must_be_unique(self):
        inventory = sample_inventory()
        self.assertEqual(len(groups.classify(inventory)), len(groups.GROUPS))
        invalid = copy.deepcopy(inventory)
        invalid['tests'].append({'name': 'new-test', 'properties': []})
        with self.assertRaisesRegex(ValueError, 'missing, duplicate'):
            groups.classify(invalid)
        invalid = copy.deepcopy(inventory)
        invalid['tests'][0]['properties'][0]['value'].append('ci-group-integration')
        with self.assertRaisesRegex(ValueError, 'missing, duplicate'):
            groups.classify(invalid)
        inventory['tests'].pop()
        with self.assertRaisesRegex(ValueError, 'empty'):
            groups.classify(inventory)

    def test_dependencies_and_fixtures_cannot_cross_groups(self):
        inventory = sample_inventory()
        inventory['tests'][0]['properties'].append({'name': 'DEPENDS', 'value': ['integration']})
        with self.assertRaisesRegex(ValueError, 'cross-group dependency'):
            groups.classify(inventory)
        inventory['tests'][0]['properties'][-1] = {'name': 'FIXTURES_SETUP', 'value': ['one']}
        inventory['tests'][1]['properties'].append({'name': 'FIXTURES_REQUIRED', 'value': ['one']})
        with self.assertRaisesRegex(ValueError, 'fixture spans'):
            groups.classify(inventory)

    def test_crash_recovery_cannot_be_optional(self):
        inventory = sample_inventory()
        crash = next(test for test in inventory['tests'] if test['name'] == 'crash-recovery')
        crash['properties'][0]['value'].append('ci-host-optional')
        crash['properties'].append({'name': 'SKIP_RETURN_CODE', 'value': 77})
        with self.assertRaisesRegex(ValueError, 'crash recovery is required'):
            groups.classify(inventory)

    def test_cannot_hide_missing_duplicate_skipped_or_not_run_tests(self):
        tests = groups.classify(sample_inventory())
        for rows in ((), (('core', 'PASS'), ('core', 'PASS')), (('integration', 'PASS'),),
                     (('core', 'FAIL'),), (('core', 'NOT RUN'),), (('core', 'SKIP'),)):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                groups.check_group(report(*rows), tests, 'core')
        self.assertEqual(groups.check_group(report(('core', 'PASS')), tests, 'core'), [])
        tests['core']['optional'] = True
        self.assertEqual(groups.check_group(report(('core', 'SKIP')), tests, 'core'), ['core'])

    def test_github_job_pages_must_cover_the_reported_total(self):
        pages = [{'total_count': 2, 'jobs': [{'id': 1}]},
                 {'total_count': 2, 'jobs': [{'id': 2}]}]
        with patch.object(groups.subprocess, 'run') as gh:
            gh.return_value = CompletedProcess([], 0, json.dumps(pages), '')
            self.assertEqual(groups.github_items('jobs-endpoint', 'jobs'), [{'id': 1}, {'id': 2}])
            self.assertEqual(gh.call_args.args[0],
                             ['gh', 'api', '--paginate', '--slurp', 'jobs-endpoint?per_page=100'])
            gh.return_value.stdout = json.dumps(pages[:1])
            with self.assertRaisesRegex(ValueError, 'incomplete jobs list'):
                groups.github_items('jobs-endpoint', 'jobs')

    def test_aggregate_checks_every_runner_and_accepts_host_prerequisite_skips(self):
        tests = groups.classify(sample_inventory())
        tests['integration']['optional'] = True
        attempts = dict.fromkeys(groups.WINDOWS_JOBS, 1)
        with tempfile.TemporaryDirectory() as temporary, redirect_stdout(io.StringIO()):
            root = Path(temporary)
            write_reports(root, attempts, tests)
            groups.reconcile(root, attempts, 'commit', 42)
            self.assertEqual(len(list(root.iterdir())), 30)
            crash_folder = root / 'tests-sanitizer-Debug-crash-recovery-1'
            crash_report = crash_folder / 'ci-results.json'
            for verdict in ('FAIL', 'SKIP', 'CANCELLED', 'NOT RUN'):
                with self.subTest(verdict=verdict), self.assertRaises(ValueError):
                    crash_report.write_text(json.dumps(report(('crash-recovery', verdict))),
                                            encoding='utf-8')
                    groups.reconcile(root, attempts, 'commit', 42)
            crash_report.write_text(json.dumps(report(('crash-recovery', 'PASS'))),
                                    encoding='utf-8')
            crash_folder.rename(crash_folder.with_name('cancelled'))
            with self.assertRaisesRegex(ValueError, 'Unexpected artifact set'):
                groups.reconcile(root, attempts, 'commit', 42)
            crash_folder.with_name('cancelled').rename(crash_folder)
            duplicate = root / 'tests-clang-Debug-core-copy-1'
            duplicate.mkdir()
            with self.assertRaisesRegex(ValueError, 'Unexpected artifact set'):
                groups.reconcile(root, attempts, 'commit', 42)
            duplicate.rmdir()
            with self.assertRaisesRegex(ValueError, 'Unexpected configuration, group or commit'):
                groups.reconcile(root, attempts, 'other', 42)
            with self.assertRaisesRegex(ValueError, 'Unexpected run ID or attempt'):
                groups.reconcile(root, attempts, 'commit', 43)
            path = root / 'tests-clang-Debug-integration-1' / 'ci-results.json'
            path.write_text(json.dumps(report(('integration', 'SKIP'))), encoding='utf-8')
            groups.reconcile(root, attempts, 'commit', 42)
            path.unlink()
            with self.assertRaisesRegex(ValueError, 'ci-results.json'):
                groups.reconcile(root, attempts, 'commit', 42)


class TestReruns(unittest.TestCase):
    rerun_job = 'msvc-Debug / mutation-a'
    run_endpoint = 'repos/owner/repo/actions/runs/42'

    def setUp(self):
        self.jobs = {}
        self.artifacts = []
        self.add_attempt(1, groups.WINDOWS_JOBS)
        mock = patch.object(groups, 'github_items', side_effect=self.github_items)
        mock.start()
        self.addCleanup(mock.stop)

    def github_items(self, endpoint, key):
        if key == 'jobs':
            return self.jobs[endpoint]
        self.assertEqual((endpoint, key), (f'{self.run_endpoint}/artifacts', 'artifacts'))
        return self.artifacts

    def add_attempt(self, attempt, names):
        jobs = self.jobs[f'{self.run_endpoint}/attempts/{attempt}/jobs'] = [
            dict(name='Windows tests (required)', status='in_progress')]
        for name in names:
            jobs.append(dict(name=name, run_id=42, head_sha='commit',
                             status='completed', conclusion='success'))
            self.artifacts.insert(0, dict(
                name=groups.artifact_name(name, attempt), id=len(self.artifacts) + 1,
                expired=False, digest='sha256:' + 'a' * 64,
                workflow_run=dict(id=42, head_sha='commit')))
        return jobs

    def select(self, attempt, head_shas=('commit',)):
        return groups.select_artifacts('owner/repo', 42, attempt, head_shas)

    def assert_selected(self, attempt, expected):
        attempts, ids = self.select(attempt)
        self.assertEqual(attempts, expected)
        self.assertEqual(len(ids), 30)
        self.assertEqual({artifact['name'] for artifact in self.artifacts if artifact['id'] in ids},
                         {groups.artifact_name(job, number) for job, number in expected.items()})
        with tempfile.TemporaryDirectory() as temporary, redirect_stdout(io.StringIO()):
            root = Path(temporary)
            write_reports(root, attempts, groups.classify(sample_inventory()))
            groups.reconcile(root, attempts, 'commit', 42)

    def test_first_attempt(self):
        self.assert_selected(1, dict.fromkeys(groups.WINDOWS_JOBS, 1))

    def test_first_attempt_with_update_validation(self):
        jobs = self.jobs[f'{self.run_endpoint}/attempts/1/jobs']
        jobs.append(dict(jobs[1], name='update_required / Update / clang'))
        self.assert_selected(1, dict.fromkeys(groups.WINDOWS_JOBS, 1))

    def test_full_rerun(self):
        self.jobs[f'{self.run_endpoint}/attempts/1/jobs'][1]['conclusion'] = 'failure'
        self.add_attempt(2, groups.WINDOWS_JOBS)
        self.assert_selected(2, dict.fromkeys(groups.WINDOWS_JOBS, 2))

    def test_partial_and_aggregate_only_reruns(self):
        jobs = self.add_attempt(2, [self.rerun_job])
        jobs.append(dict(jobs[1], name='update_required / Update / clang'))
        expected = dict.fromkeys(groups.WINDOWS_JOBS, 1)
        expected[self.rerun_job] = 2
        self.assert_selected(2, expected)
        self.add_attempt(3, [])
        self.assert_selected(3, expected)

    def test_missing_expired_or_corrupt_latest_artifact_cannot_use_older_one(self):
        self.add_attempt(2, [self.rerun_job])
        name = groups.artifact_name(self.rerun_job, 2)
        latest = self.artifacts[0]
        for field, value, message in (
                ('expired', True, 'missing or expired'),
                ('digest', 'invalid', 'SHA-256 digest')):
            with self.subTest(field=field), patch.dict(latest, {field: value}):
                with self.assertRaisesRegex(ValueError, message) as error:
                    self.select(2)
                self.assertIn(name, str(error.exception))
        self.artifacts.pop(0)
        with self.assertRaisesRegex(ValueError, f'missing or expired.*{name}'):
            self.select(2)

    def test_latest_failed_or_unfinished_job_cannot_use_older_success(self):
        job = self.add_attempt(2, [self.rerun_job])[1]
        for status, conclusion in (('completed', 'failure'), ('in_progress', None),
                                   ('completed', 'skipped')):
            with self.subTest(status=status, conclusion=conclusion):
                job.update(status=status, conclusion=conclusion)
                with self.assertRaisesRegex(ValueError, r'mutation-a: latest job \(attempt 2\)'):
                    self.select(2)

    def test_wrong_run_or_sha_is_rejected(self):
        job = self.jobs[f'{self.run_endpoint}/attempts/1/jobs'][1]
        origin = self.artifacts[0]['workflow_run']
        for record, field, value in ((job, 'run_id', 43), (job, 'head_sha', 'other'),
                                     (origin, 'id', 43), (origin, 'head_sha', 'other')):
            with self.subTest(record=record, field=field), patch.dict(record, {field: value}):
                with self.assertRaisesRegex(ValueError, 'unexpected (job|artifact) run ID or SHA'):
                    self.select(1)

    def test_pr_head_metadata_does_not_change_required_inventory_commit(self):
        for job in self.jobs[f'{self.run_endpoint}/attempts/1/jobs'][1:]:
            job['head_sha'] = 'pr-head'
        for artifact in self.artifacts:
            artifact['workflow_run']['head_sha'] = 'pr-head'
        attempts, _ = self.select(1, ('commit', 'pr-head'))
        with tempfile.TemporaryDirectory() as temporary, redirect_stdout(io.StringIO()):
            root = Path(temporary)
            write_reports(root, attempts, groups.classify(sample_inventory()))
            groups.reconcile(root, attempts, 'commit', 42)
            with self.assertRaisesRegex(ValueError, 'Unexpected configuration, group or commit'):
                groups.reconcile(root, attempts, 'pr-head', 42)

    def test_duplicate_jobs_and_artifacts_are_rejected(self):
        jobs = self.jobs[f'{self.run_endpoint}/attempts/1/jobs']
        jobs.append(jobs[1].copy())
        with self.assertRaisesRegex(ValueError, 'duplicate Windows job'):
            self.select(1)
        jobs.pop()
        self.artifacts.append(dict(self.artifacts[0], id=999))
        with self.assertRaisesRegex(ValueError, 'duplicate Windows test artifact'):
            self.select(1)

    def test_artifact_without_matching_matrix_job_is_rejected(self):
        self.add_attempt(2, [])
        for name in (groups.artifact_name(self.rerun_job, 2), 'tests-unknown-core-1'):
            with self.subTest(name=name), patch.dict(self.artifacts[0], {'name': name}):
                with self.assertRaisesRegex(ValueError, f'Unexpected Windows test artifact {name}'):
                    self.select(2)

    def test_missing_and_unexpected_matrix_jobs_are_rejected(self):
        jobs = self.jobs[f'{self.run_endpoint}/attempts/1/jobs']
        job = jobs.pop()
        with self.assertRaisesRegex(ValueError, f'Missing Windows jobs.*{job["name"]}'):
            self.select(1)
        for name in ('unknown / core', 'msvc-Release / typo',
                     'update_required_extra / Update / clang'):
            with self.subTest(name=name):
                jobs.append(dict(job, name=name))
                with self.assertRaisesRegex(ValueError, f'unexpected Windows job {name}'):
                    self.select(1)
                jobs.pop()

    def test_missing_directory_or_corrupt_latest_report_fails_aggregation(self):
        self.add_attempt(2, [self.rerun_job])
        attempts, _ = self.select(2)
        with tempfile.TemporaryDirectory() as temporary, redirect_stdout(io.StringIO()):
            root = Path(temporary) / 'ci-reports'
            with self.assertRaisesRegex(ValueError, 'CI reports directory is missing.*30 artifacts'):
                groups.reconcile(root, attempts, 'commit', 42)
            root.mkdir()
            write_reports(root, attempts, groups.classify(sample_inventory()))
            latest = root / groups.artifact_name(self.rerun_job, 2)
            inventory = latest / 'test-inventory.json'
            original = json.loads(inventory.read_text(encoding='utf-8'))
            inventory.write_text(json.dumps(dict(original, attempt='1')), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, f'{latest.name}: Unexpected run ID or attempt'):
                groups.reconcile(root, attempts, 'commit', 42)
            inventory.write_text(json.dumps(original), encoding='utf-8')
            (latest / 'ci-results.json').write_text('{', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, f'{latest.name}: Expecting'):
                groups.reconcile(root, attempts, 'commit', 42)


if __name__ == '__main__':
    unittest.main()

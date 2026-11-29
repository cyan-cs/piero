"""Check Windows CI coverage without invoking a hosted runner."""
import copy
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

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

    def test_aggregate_checks_every_runner_and_requires_all_passed_for_release(self):
        tests = groups.classify(sample_inventory())
        tests['integration']['optional'] = True
        with tempfile.TemporaryDirectory() as temporary, redirect_stdout(io.StringIO()):
            root = Path(temporary)
            for config in groups.CONFIGURATIONS:
                for group in groups.GROUPS:
                    folder = root / f'tests-{config}-{group}-1'
                    folder.mkdir()
                    record = dict(configuration=config, group=group, commit='commit', tests=tests)
                    (folder / 'test-inventory.json').write_text(json.dumps(record), encoding='utf-8')
                    (folder / 'ci-results.json').write_text(
                        json.dumps(report((group, 'PASS'))), encoding='utf-8')
            self.assertTrue(groups.reconcile(root, '1', 'commit'))
            self.assertEqual(len(list(root.iterdir())), 30)
            crash_folder = root / 'tests-sanitizer-Debug-crash-recovery-1'
            crash_report = crash_folder / 'ci-results.json'
            for verdict in ('FAIL', 'SKIP', 'CANCELLED', 'NOT RUN'):
                with self.subTest(verdict=verdict), self.assertRaises(ValueError):
                    crash_report.write_text(json.dumps(report(('crash-recovery', verdict))),
                                            encoding='utf-8')
                    groups.reconcile(root, '1', 'commit')
            crash_report.write_text(json.dumps(report(('crash-recovery', 'PASS'))),
                                    encoding='utf-8')
            crash_folder.rename(crash_folder.with_name('cancelled'))
            with self.assertRaisesRegex(ValueError, 'Unexpected artifact set'):
                groups.reconcile(root, '1', 'commit')
            crash_folder.with_name('cancelled').rename(crash_folder)
            duplicate = root / 'tests-clang-Debug-core-copy-1'
            duplicate.mkdir()
            with self.assertRaisesRegex(ValueError, 'Unexpected artifact set'):
                groups.reconcile(root, '1', 'commit')
            duplicate.rmdir()
            with self.assertRaisesRegex(ValueError, 'Unexpected configuration, group or commit'):
                groups.reconcile(root, '1', 'other')
            path = root / 'tests-clang-Debug-integration-1' / 'ci-results.json'
            path.write_text(json.dumps(report(('integration', 'SKIP'))), encoding='utf-8')
            self.assertFalse(groups.reconcile(root, '1', 'commit'))
            path.unlink()
            with self.assertRaisesRegex(ValueError, 'ci-results.json'):
                groups.reconcile(root, '1', 'commit')


if __name__ == '__main__':
    unittest.main()

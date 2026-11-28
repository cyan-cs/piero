"""Check release decisions without writing to GitHub."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import release_windows as release


class ReleaseWindows(unittest.TestCase):
    def test_semver_precedence(self):
        ordered = ('1.0.0-alpha', '1.0.0-alpha.1', '1.0.0-alpha.beta',
                   '1.0.0-beta', '1.0.0-beta.2', '1.0.0-beta.11',
                   '1.0.0-rc.1', '1.0.0', '1.0.2', '1.0.10')
        self.assertEqual(sorted(reversed(ordered), key=release.version_key), list(ordered))
        self.assertEqual(release.version_key('1.0.0+first'), release.version_key('1.0.0+second'))
        with self.assertRaises(ValueError):
            release.version_key('1.0.0-01')

    def test_release_requires_new_unclaimed_precedence(self):
        existing = [{'tag_name': 'v1.0.0', 'draft': False}]
        self.assertFalse(release.is_candidate('0.0.3-dev', (), []))
        self.assertTrue(release.is_candidate('0.0.3', (), []))
        self.assertFalse(release.is_candidate('1.0.0', (), existing))
        self.assertFalse(release.is_candidate('1.0.0+changed', (), existing))
        self.assertFalse(release.is_candidate('0.9.9', (), existing))
        for _ in range(2):
            self.assertTrue(release.is_candidate('1.0.1', (), existing))
        self.assertFalse(release.is_candidate('1.0.1', ('1.0.1',), existing))
        self.assertFalse(release.is_candidate(
            '1.0.1', (), existing + [{'tag_name': 'v1.0.1', 'draft': True}]))
        with self.assertRaises(ValueError):
            release.is_candidate('1.0.1', (), [{'tag_name': 'unknown', 'draft': False}])

    def test_missing_or_skipped_ci_reports_block_publication(self):
        report = {'schema': 1, 'report_status': 'COMPLETE',
                  'counts': {'PASS': 1, 'FAIL': 0, 'SKIP': 0, 'NOT RUN': 0},
                  'tests': [{'name': 'app', 'status': 'PASS'}]}
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            with self.assertRaises(FileNotFoundError):
                release.check_reports(root, '1')
            for name in release.CI_REPORTS:
                path = root / f'tests-{name}-1' / 'ci-results.json'
                path.parent.mkdir()
                path.write_text(json.dumps(report), encoding='utf-8')
            release.check_reports(root, '1')
            report['tests'][0]['status'] = 'SKIP'
            path.write_text(json.dumps(report), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'required tests'):
                release.check_reports(root, '1')

    def test_non_main_event_is_rejected(self):
        with patch.dict(release.os.environ, {'GITHUB_REF': 'refs/heads/topic',
                                             'GITHUB_EVENT_NAME': 'push',
                                             'GITHUB_SHA': 'a' * 40}):
            with self.assertRaisesRegex(ValueError, 'main push'):
                release.request()

    def test_publication_fails_closed_before_creating_tag(self):
        sha = 'a' * 40
        package = Path('release')
        with (patch.dict(release.os.environ, {'PIERO_RELEASE_APPROVAL': f'{sha}:verified'}),
              patch.object(release, 'package_digest', return_value='altered'),
              patch.object(release, 'api') as api):
            with self.assertRaisesRegex(ValueError, 'Package hash'):
                release.publish(sha, '1.0.1', package, 'verified')
            with self.assertRaisesRegex(ValueError, 'qualification'):
                release.publish(sha, '1.0.1', package, 'altered')
            api.assert_not_called()

    def test_create_only_tag_then_verified_release(self):
        sha = 'a' * 40
        package = Path('release')
        tag_ref = {'ref': 'refs/tags/v1.0.1-rc.1',
                   'object': {'type': 'commit', 'sha': sha}}
        with (patch.dict(release.os.environ, {'PIERO_RELEASE_APPROVAL': f'{sha}:digest',
                                             'GITHUB_REPOSITORY': 'owner/piero'}),
              patch.object(release, 'package_digest', return_value='digest'),
              patch.object(release, 'eligible', side_effect=[False, True]),
              patch.object(release, 'api', return_value=tag_ref) as api,
              patch.object(release, 'command', return_value='published') as command):
            release.publish(sha, '1.0.1-rc.1', package, 'digest')
            api.assert_not_called()
            command.assert_not_called()
            release.publish(sha, '1.0.1-rc.1', package, 'digest')
            api.assert_called_once_with('git/refs', '--method', 'POST', '-f',
                                        'ref=refs/tags/v1.0.1-rc.1', '-f', f'sha={sha}')
            command.assert_called_once_with(
                'gh', 'release', 'create', 'v1.0.1-rc.1',
                str(package / 'piero-windows-x64.zip'),
                str(package / 'piero-Setup-x64.exe'), '--verify-tag',
                '--repo', 'owner/piero', '--generate-notes', '--title', 'v1.0.1-rc.1',
                '--prerelease', '--latest=false')

    def test_tag_claim_failure_stops_before_releasing(self):
        sha = 'a' * 40
        with (patch.dict(release.os.environ, {'PIERO_RELEASE_APPROVAL': f'{sha}:digest'}),
              patch.object(release, 'package_digest', return_value='digest'),
              patch.object(release, 'eligible', return_value=True),
              patch.object(release, 'api', side_effect=ValueError('Tag already exists')),
              patch.object(release, 'command') as command):
            with self.assertRaisesRegex(ValueError, 'Tag already exists'):
                release.publish(sha, '1.0.1', Path('release'), 'digest')
            command.assert_not_called()

    def test_qualification_digest_covers_both_release_assets(self):
        with tempfile.TemporaryDirectory() as temp:
            package = Path(temp)
            (package / 'piero-windows-x64.zip').write_bytes(b'portable')
            setup = package / 'piero-Setup-x64.exe'
            with self.assertRaises(FileNotFoundError):
                release.package_digest(package)
            setup.touch()
            with self.assertRaisesRegex(ValueError, 'Empty release asset'):
                release.package_digest(package)
            setup.write_bytes(b'installer')
            before = release.package_digest(package)
            setup.write_bytes(b'changed installer')
            self.assertNotEqual(release.package_digest(package), before)


if __name__ == '__main__':
    unittest.main()

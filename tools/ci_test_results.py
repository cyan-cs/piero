"""Publish only an allowlisted CTest result summary, never raw test output."""
import argparse
import json
import math
import re
import xml.etree.ElementTree as ET
from pathlib import Path


CONPTY_CHECKS = frozenset({
    'dependent_checks',
    'dirsize_changes_no_file',
    'dirsize_r_forgets_the_totals',
    'dirsize_rows_start_without_sizes',
    'dirsize_state_line_says_how_many',
    'dirsize_totals_are_drawn',
    'dupes_cancel_changes_nothing',
    'dupes_copy_is_not_offered',
    'dupes_ctrl_a_is_not_offered',
    'dupes_delete_asks_once',
    'dupes_finds_the_three_equal_files',
    'dupes_list_is_shown',
    'dupes_lists_the_group_and_nothing_else',
    'dupes_the_last_copy_cannot_be_marked',
    'ntfsfacts_changes_no_file',
    'ntfsfacts_list_is_shown',
    'ntfsfacts_new_complete_frame',
    'ntfsfacts_second_name_counted',
    'ntfsfacts_stream_name_and_size',
    'ntfsfacts_volume_is_named',
    'ntfsfacts_fixture_volume',
    'search_cancel_changes_nothing',
    'search_copy_of_several_folders_is_refused',
    'search_delete_asks_once_for_every_folder',
    'search_empty_query_is_refused',
    'search_enter_shows_it_in_its_folder',
    'search_finds_below_the_folder',
    'search_list_is_shown',
    'search_rows_show_the_folder_and_the_name',
    'search_starts_from_the_folder_on_screen',
    'search_wrong_query_is_refused',
    'word_motion_typeahead_is_preserved',
})

NTFS_SCREEN_FIELDS = ('from_listing', 'fresh', 'accepted', 'info', 'name', 'target',
                      'streams', 'stream', 'names', 'links', 'volume', 'fs_match',
                      'volume_unknown', 'facts')
NTFS_SCREEN = re.compile('NTFS screen ' + ' '.join(
    field + '=([01])' for field in NTFS_SCREEN_FIELDS))
NTFS_VOLUME = re.compile(
    r'NTFS volume probe=(ntfs|refs|exfat|fat32|other|root_failed|volume_failed) '
    r'win32=([0-9]{1,10}) root=(ok|failed) root_win32=([0-9]{1,10})')


def conpty_diagnostics(case):
    records = []
    for line in (case.findtext('system-out') or '').splitlines():
        match = re.fullmatch(
            r'CONPTY wait_failed reason=(timeout|input_write|capture|child_exit) '
            r'elapsed_ms=([0-9]{1,12}) input_bytes=([0-9]{1,12}) '
            r'output_bytes=([0-9]{1,12}) parser=([0-4]) win32=([0-9]{1,10})', line)
        if match:
            records.append(dict(reason=match[1], elapsed_ms=int(match[2]),
                                input_bytes=int(match[3]), output_bytes=int(match[4]),
                                parser=int(match[5]), win32=int(match[6])))
        else:
            write = re.fullmatch(r'CONPTY input_write_failed win32=([0-9]{1,10}) '
                                 r'sent=([0-9]{1,12})', line)
            if write:
                records.append(dict(reason='input_write', win32=int(write[1]),
                                    input_bytes=int(write[2])))
            match = re.fullmatch(r'(FAIL|NOT RUN) check=([A-Za-z0-9_]{1,96}) '
                                 r'(?:rep=[0-9]{1,6}|reason=prerequisite_failed)', line)
            if match and match[2] in CONPTY_CHECKS:
                records.append(dict(status=match[1], check=match[2]))
            if case.get('name') == 'ntfsfacts_e2e':
                screen = NTFS_SCREEN.fullmatch(line)
                volume = NTFS_VOLUME.fullmatch(line)
                if screen:
                    records.append(dict(kind='ntfs_screen', **dict(zip(
                        NTFS_SCREEN_FIELDS, map(int, screen.groups())))))
                if volume:
                    records.append(dict(kind='ntfs_volume', probe=volume[1],
                                        win32=int(volume[2]), root=volume[3],
                                        root_win32=int(volume[4])))
        if len(records) == 32:
            break
    return records


COPY_CASES = frozenset({
    'a_copy_killed_between_the_two_renames_keeps_the_old_file',
    'a_dead_writers_old_version_is_put_back_never_deleted',
    'a_failure_below_a_sub_folder_keeps_its_full_path',
    'a_file_is_copied_exactly_with_what_a_copy_can_keep',
    'a_folder_that_is_there_is_merged_and_files_follow_the_policy',
    'a_folder_with_a_very_long_path_is_copied',
    'a_junction_or_the_same_folder_is_not_entered_by_a_merge',
    'a_killed_copy_leaves_only_what_the_journal_can_remove',
    'a_merge_names_each_parent_and_stages_new_folders',
    'a_move_removes_the_source_only_after_a_verified_copy',
    'a_moved_folder_that_changed_meanwhile_is_kept',
    'a_source_folder_cannot_be_swapped_while_it_is_read',
    'a_source_rewritten_to_the_same_size_is_not_copied',
    'a_source_that_is_not_what_was_chosen_is_not_copied',
    'a_temporary_without_an_identity_is_kept_and_recorded',
    'a_tree_is_copied_with_every_file_compared',
    'an_empty_folder_is_removed_only_on_its_own_identity',
    'an_unfinished_folder_is_not_left_behind',
    'cancelling_leaves_nothing_behind',
    'cleanup',
    'every_item_a_job_made_is_registered_once',
    'keep_both_gives_the_new_ones_the_next_free_name',
    'links_are_not_followed_and_say_so',
    'nothing_at_the_destination_is_lost_or_merged',
    'recycle_preflight',
    'recycling_a_folder_and_the_bin_limits',
    'recycling_checks_what_it_is_asked_to_remove',
    'setup',
    'the_destination_must_be_the_folder_that_was_checked',
    'the_journal_resolves_what_a_dead_writer_left',
    'the_object_the_shell_takes_must_be_the_one_that_was_checked',
    'verification_choices_follow_the_plan',
    'weak_identities_take_part_in_a_plain_copy_only',
})

COPY_PHASES = frozenset({
    'begin', 'end', 'argv_failed', 'junction_begin', 'junction_end',
    'engine_begin', 'engine_end',
})
COPY_CHILD_PHASES = frozenset({
    'start', 'event_failed', 'start_failed', 'started', 'boundary',
    'boundary_failed', 'terminate', 'exit', 'exit_failed',
})


def copy_mutation_diagnostics(case):
    records = []
    for line in (case.findtext('system-out') or '').splitlines():
        monitor = re.fullmatch(
            r'COPYMONITOR role=(control|mutant) elapsed_ms=([0-9]{1,12}) '
            r'timeout_ms=([0-9]{1,12}) state=([0-6]) win32=([0-9]{1,10}) '
            r'exit_known=([01]) exit=(-?[0-9]{1,10})', line)
        boundary = re.fullmatch(
            r'COPYENGINE case=([a-z_]{1,96}) phase=([a-z_]{1,32}) '
            r'elapsed_ms=([0-9]{1,12}) win32=([0-9]{1,10})', line)
        child = re.fullmatch(
            r'COPYCHILD phase=([a-z_]{1,32}) elapsed_ms=([0-9]{1,12}) '
            r'win32=([0-9]{1,10}) exit=([0-9]{1,10})', line)
        if monitor:
            records.append(dict(role=monitor[1], elapsed_ms=int(monitor[2]),
                                timeout_ms=int(monitor[3]), state=int(monitor[4]),
                                win32=int(monitor[5]),
                                exit_code=int(monitor[7]) if monitor[6] == '1' else None))
        elif boundary and boundary[1] in COPY_CASES and boundary[2] in COPY_PHASES:
            records.append(dict(case=boundary[1], phase=boundary[2],
                                elapsed_ms=int(boundary[3]), win32=int(boundary[4])))
        elif child and child[1] in COPY_CHILD_PHASES:
            records.append(dict(child_phase=child[1], elapsed_ms=int(child[2]),
                                win32=int(child[3]), exit_code=int(child[4])))
        if len(records) == 49:
            break
    return records


def summary(path):
    limit = 16 * 1024 * 1024
    with path.open('rb') as stream:
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise ValueError('Unsafe or oversized report')
    text = raw.decode('utf-8-sig')
    if '\0' in text or '<!DOCTYPE' in text or '<!ENTITY' in text:
        raise ValueError('Unsafe report declaration')
    root = ET.fromstring(text)
    if root.tag not in ('testsuite', 'testsuites'):
        raise ValueError('Not a JUnit report')
    tests = []
    elements = {'failures': 0, 'errors': 0, 'skipped': 0}
    for case in root.iter('testcase'):
        name = case.get('name', '')
        if not re.fullmatch(r'[A-Za-z0-9_.:-]{1,128}', name):
            raise ValueError('Unexpected test identifier')
        seconds = float(case.get('time', '0'))
        if not math.isfinite(seconds) or seconds < 0:
            raise ValueError('Invalid duration')
        for attribute, child in (('failures', 'failure'), ('errors', 'error'), ('skipped', 'skipped')):
            elements[attribute] += int(case.find(child) is not None)
        if case.find('failure') is not None or case.find('error') is not None:
            status = 'FAIL'
        elif case.find('skipped') is not None:
            status = 'SKIP'
        elif case.get('status') == 'notrun':
            status = 'NOT RUN'
        elif case.get('status', 'run') in ('run', ''):
            status = 'PASS'
        else:
            raise ValueError('Unknown test status')
        item = dict(name=name, status=status, seconds=seconds)
        if status == 'FAIL':
            diagnostics = (copy_mutation_diagnostics(case)
                           if name == 'release_mutations_test_copyengine_win'
                           else conpty_diagnostics(case))
            if diagnostics:
                item['diagnostics'] = diagnostics
        tests.append(item)
    if not tests or len({x['name'] for x in tests}) != len(tests):
        raise ValueError('Empty or ambiguous report')
    if 'tests' in root.attrib and int(root.attrib['tests']) != len(tests):
        raise ValueError('Incomplete report')
    if any(key in root.attrib and int(root.attrib[key]) != value for key, value in elements.items()):
        raise ValueError('Contradictory report totals')
    counts = {s: sum(t['status'] == s for t in tests) for s in ('PASS', 'FAIL', 'SKIP', 'NOT RUN')}
    return dict(schema=1, report_status='COMPLETE', counts=counts, tests=tests,
                release_status='RELEASE BLOCKED')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('junit', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        result = summary(args.junit)
    except FileNotFoundError:
        result = dict(schema=1, report_status='NOT RUN', reason='CTest report absent; configure/build/test may not have completed', release_status='RELEASE BLOCKED')
    except (OSError, ValueError, ET.ParseError):
        result = dict(schema=1, report_status='INVALID', reason='CTest report could not be validated', release_status='RELEASE BLOCKED')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('CTest artifact summary: ' + result['report_status'] + ' (raw output excluded)')
    return int(result['report_status'] != 'COMPLETE' or result.get('counts', {}).get('FAIL', 0) or result.get('counts', {}).get('NOT RUN', 0))


if __name__ == '__main__':
    raise SystemExit(bool(main()))

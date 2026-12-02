/*
 * NTFS facts in the details window (`i`) through the real product: a file with
 * an alternate stream and a second name shows both, the window changes no file,
 * and Esc closes it (DR-DRAFT-026). Included by p0_conpty_host.c after
 * p0_state_gate.c and p0_dirsize.c, whose helpers (gate_*) it uses.
 */

#include "fs/wf_ntfsfacts.h"

static bool ntfs_make_files(Gate *g)
{
	wchar_t a[1100], b[1100], s[1120];

	if (!gate_path(g, L"browse\\a.txt", a) ||
	        !gate_path(g, L"browse\\b.txt", b) || !gate_write(a, "main")) {
		return false;
	}
	swprintf(s, 1120, L"%ls:alpha", a);
	if (!gate_write(s, "12345")) {
		return false;
	}
	return CreateHardLinkW(b, a, NULL) != 0;
}

static bool ntfs_info_shown(const char *screen)
{
	for (const char *row = screen; row && *row;) {
		row += strspn(row, " \t\r");
		if (!strncmp(row, "INFO", 4)) {
			const char *tail = row + 4 + strspn(row + 4, " \t\r");
			if (!*tail || *tail == '\n') {
				return true;
			}
		}
		row = strchr(row, '\n');
		row = row ? row + 1 : NULL;
	}
	return false;
}

/* INFO wraps a field across physical rows. Start at its label and stop at the
 * next label so text from a different field cannot satisfy this one. */
static bool ntfs_field(const char *screen, const char *label, char out[512])
{
	const char label_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopq"
	                           "rstuvwxyz0123456789-";
	size_t used = 0, label_n = strlen(label);
	bool found = false, blank = false;
	out[0] = '\0';
	for (const char *row = screen; *row;) {
		const char *end = strchr(row, '\n');
		end = end ? end : row + strlen(row);
		const char *p = row + strspn(row, " \t\r");
		const char *colon = p + strspn(p, label_chars);
		/* A one-letter drive prefix is part of a path, not a label. */
		if (colon < end && colon - p > 1 && *colon == ':') {
			if (found) {
				break;
			}
			found = (size_t)(colon - p) == label_n &&
			        !memcmp(p, label, label_n);
			p = colon + 1;
		}
		if (found) {
			for (; p < end; p++) {
				if (*p == ' ' || *p == '\t' || *p == '\r') {
					blank = true;
					continue;
				}
				if (used + (used && blank ? 2u : 1u) >= 512) {
					out[0] = '\0';
					return true;
				}
				if (used && blank) {
					out[used++] = ' ';
				}
				out[used++] = *p;
				blank = false;
			}
			blank = true;
		}
		row = *end ? end + 1 : end;
	}
	out[used] = '\0';
	return found;
}

static bool ntfs_volume_shown(const char *value)
{
	const char *last = value + strlen(value);
	const char *end = last;
	for (const char *serial = value;
	        (serial = strstr(serial, " serial")) != NULL; serial += 7) {
		if (!serial[7] || serial[7] == ' ') {
			end = serial;
		}
	}
	if (end == last && end - value > 4 &&
	        (end - value < 6 || end[-6] != '\\')) {
		return false;
	}
	return end - value >= 4 && !memcmp(end - 4, "NTFS", 4) &&
	        (end - value == 4 || end[-5] == ' ');
}

typedef struct
{
	bool info, name, target, streams, stream, names, links, volume, ntfs,
	        volume_unknown, facts;
} NtfsScreen;

static NtfsScreen ntfs_screen(const char *screen)
{
	char value[512];
	NtfsScreen result = {0};
	result.info = ntfs_info_shown(screen);
	result.name = ntfs_field(screen, "Name", value);
	result.target = result.name && !strcmp(value, "a.txt");
	result.streams = ntfs_field(screen, "Streams", value);
	result.stream = result.streams && !strcmp(value, "alpha 5 bytes");
	result.names = ntfs_field(screen, "Names", value);
	result.links = result.names &&
	        !strcmp(value, "2 (this one and 1 other hard links)");
	result.volume = ntfs_field(screen, "Volume", value);
	result.ntfs = result.volume && ntfs_volume_shown(value);
	result.volume_unknown = result.volume && !strcmp(value, "unknown");
	result.facts = ntfs_field(screen, "Facts", value);
	return result;
}

static bool ntfs_screen_complete(const char *screen, const void *context)
{
	(void)context;
	NtfsScreen result = ntfs_screen(screen);
	return result.info && result.target && result.stream && result.links &&
	        result.ntfs;
}

/* Run the same two volume queries on the owned fixture for diagnostics only. */
static void ntfs_probe_volume(Gate *g)
{
	wchar_t path[1100], fs[WF_NF_FS_NAME], root[MAX_PATH + 1];
	DWORD error = 0, root_error = 0, serial = 0, flags = 0;
	const char *probe = "fixture_path_failed", *root_result = "skipped";
	if (gate_path(g, L"browse\\a.txt", path)) {
		HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES,
		        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		        NULL, OPEN_EXISTING,
		        FILE_FLAG_BACKUP_SEMANTICS |
		                FILE_FLAG_OPEN_REPARSE_POINT,
		        NULL);
		if (file == INVALID_HANDLE_VALUE) {
			error = GetLastError();
			probe = "open_failed";
		} else {
			if (GetVolumeInformationByHandleW(file, NULL, 0,
			            &serial, NULL, &flags, fs, ARRAYSIZE(fs))) {
				probe = !_wcsicmp(fs, L"NTFS") ? "ntfs"
				                               : "other";
				if (GetVolumePathNameW(path, root, MAX_PATH)) {
					root_result = "ok";
				} else {
					root_error = GetLastError();
					root_result = "failed";
				}
			} else {
				error = GetLastError();
				probe = "volume_failed";
			}
			CloseHandle(file);
		}
	}
	printf("NTFS volume probe=%s win32=%lu root=%s root_win32=%lu\n", probe,
	        error, root_result, root_error);
}

static int scn_ntfsfacts(Ev *e)
{
	Gate *g = calloc(1, sizeof *g);
	char *before = NULL, *after = NULL;
	bool ok = false;
	int fails = e->fails;

	if (!g || !gate_wanted("ntfsfacts")) {
		free(g);
		return 0;
	}
	if (!gate_open(g, e, "ntfsfacts") || !ntfs_make_files(g) ||
	        !gate_write(g->cfg, DIRSIZE_CONFIG) || !gate_launch(g)) {
		goto done;
	}
	ok = dirsize_row(g, "a.txt", NULL, 8000);
	ev_check(e, "ntfsfacts_list_is_shown", 0, "a.txt listed",
	        ok ? "observed" : "missing", ok);
	if (!ok) {
		goto done;
	}
	before = gate_tree_text(g->browse);
	size_t bytes_before =
	        pty_snapshot(&g->pr.p, g->pr.screen, sizeof g->pr.screen);
	size_t last_bytes = bytes_before;
	bool started_from_listing = !ntfs_info_shown(g->pr.screen);
	ok = false;
	if (started_from_listing) {
		pty_send(&g->pr.p, "i", 1);
		ok = product_wait_screen(&g->pr.p, g->pr.screen,
		        sizeof g->pr.screen, ntfs_screen_complete, NULL,
		        bytes_before + 1, &last_bytes, e2e_wait_ms(8000));
	}
	NtfsScreen shown = ntfs_screen(g->pr.screen);
	printf("NTFS screen from_listing=%d fresh=%d accepted=%d info=%d "
	       "name=%d target=%d streams=%d stream=%d names=%d links=%d "
	       "volume=%d ntfs=%d volume_unknown=%d facts=%d\n",
	        started_from_listing, last_bytes > bytes_before, ok, shown.info,
	        shown.name, shown.target, shown.streams, shown.stream,
	        shown.names, shown.links, shown.volume, shown.ntfs,
	        shown.volume_unknown, shown.facts);
	ntfs_probe_volume(g);
	product_snapshot(&g->pr, "ntfsfacts_window");
	ev_check(e, "ntfsfacts_new_complete_frame", 0,
	        "fresh INFO frame for a.txt with all fields",
	        ok ? "observed" : "missing", ok);
	ev_check(e, "ntfsfacts_stream_name_and_size", 0, "alpha  5 bytes",
	        shown.stream ? "observed" : "missing", shown.stream);
	ev_check(e, "ntfsfacts_second_name_counted", 0,
	        "2 (this one and 1 other hard links)",
	        shown.links ? "observed" : "missing", shown.links);
	ev_check(e, "ntfsfacts_volume_is_named", 0, "NTFS in the Volume line",
	        shown.ntfs ? "observed" : "missing", shown.ntfs);
	if (!ok) {
		goto done;
	}
	pty_send(&g->pr.p, "\x1b", 1);
	after = gate_tree_text(g->browse);
	ok = before && after && !strcmp(before, after);
	ev_check(e, "ntfsfacts_changes_no_file", 0, "tree as before",
	        ok ? "unchanged" : "CHANGED", ok);
	ok = ok && gate_quit(g);
done:
	free(before);
	free(after);
	return gate_first_run_end(g, e, ok, fails) ? (g_gate_skips ? 77 : 0)
	                                           : 1;
}

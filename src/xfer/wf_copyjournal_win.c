#include "wf_copyjournal_win.h"
#include "wf_copyjournal_legacy.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winternl.h>

#include "../path/wf_path.h"
#include "../path/wf_canonical_win.h"
#include "../fs/wf_fileops_win.h"
#include "../base/wf_macro.h"

#define LINE_MAX_BYTES 6000u
#define JOURNAL_MAX_BYTES (16u << 20)
#define HISTORY_SCAN_BYTES (2u * JOURNAL_MAX_BYTES)
static const char receipt_header[] = "PIERO-COPY-RECEIPTS 2\n";
static uint64_t history_scanned;

struct WfCopyJournal
{
	HANDLE file;
	DWORD pid;
	uint64_t start;
	bool failed;
};

/* Receipts are an untrusted inventory, never deletion/rename authority.
 * A whole-file byte lock serializes cooperating readers/writers without waiting.
 * It does not protect against mapped writes; inspection still cannot mutate
 * any recorded target or truncate the log, even if its contents are forged. */
static bool journal_lock(HANDLE file)
{
	OVERLAPPED lock = {0};
	return LockFileEx(file,
	               LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0,
	               MAXDWORD, 0, &lock) != 0;
}

static bool journal_unlock(HANDLE file)
{
	OVERLAPPED lock = {0};
	return UnlockFileEx(file, 0, MAXDWORD, 0, &lock) != 0;
}

static bool journal_size(HANDLE file, uint64_t *bytes)
{
	FILE_STANDARD_INFO standard;
	FILE_ATTRIBUTE_TAG_INFO tag;
	if (GetFileType(file) != FILE_TYPE_DISK) {
		SetLastError(ERROR_ACCESS_DENIED);
		return false;
	}
	if (!GetFileInformationByHandleEx(
	            file, FileStandardInfo, &standard, sizeof standard) ||
	        !GetFileInformationByHandleEx(
	                file, FileAttributeTagInfo, &tag, sizeof tag)) {
		return false;
	}
	if (standard.Directory || standard.DeletePending ||
	        standard.NumberOfLinks != 1 ||
	        (tag.FileAttributes &
	                (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
	                        FILE_ATTRIBUTE_RECALL_ON_OPEN |
	                        FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))) {
		SetLastError(ERROR_ACCESS_DENIED);
		return false;
	}
	if (standard.EndOfFile.QuadPart < 0 ||
	        (uint64_t)standard.EndOfFile.QuadPart > JOURNAL_MAX_BYTES) {
		SetLastError(ERROR_FILE_TOO_LARGE);
		return false;
	}
	*bytes = (uint64_t)standard.EndOfFile.QuadPart;
	return true;
}

static bool hexadecimal(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (!((s[i] >= '0' && s[i] <= '9') ||
		            (s[i] >= 'a' && s[i] <= 'f') ||
		            (s[i] >= 'A' && s[i] <= 'F'))) {
			return false;
		}
	}
	return n != 0;
}

static bool receipt_valid(const char *s, size_t n)
{
	if (n < 9 || !strchr("ICAVGD", s[0]) || s[1] != ' ') {
		return false;
	}
	size_t begin = 2, end = begin;
	uint64_t pid = 0;
	while (end < n && s[end] != ' ') {
		if (s[end] < '0' || s[end] > '9' || end - begin >= 10) {
			return false;
		}
		pid = pid * 10 + (unsigned)(s[end++] - '0');
	}
	if (end == begin || pid == 0 || pid > MAXDWORD || end == n) {
		return false;
	}
	begin = ++end;
	while (end < n && s[end] != ' ') {
		end++;
	}
	if (end == n || end - begin > 16 ||
	        !hexadecimal(s + begin, end - begin)) {
		return false;
	}
	begin = ++end;
	while (end < n && s[end] != ' ') {
		end++;
	}
	if (end == n) {
		return false;
	}
	if (s[0] == 'I') {
		if (end - begin != 1 || s[begin] != '-') {
			return false;
		}
	} else if (end - begin != 49 || s[begin + 16] != ':' ||
	        !hexadecimal(s + begin, 16) ||
	        !hexadecimal(s + begin + 17, 32)) {
		return false;
	}
	if (++end == n) {
		return false;
	}
	if (strchr("ICA", s[0]) && n - end == 1 && s[end] == '-') {
		return false;
	}
	size_t separators = 0;
	for (size_t i = end; i < n; i++) {
		if (s[i] == '|') {
			separators++;
		}
		if (s[i] == '%') {
			if (n - i < 3 || !hexadecimal(s + i + 1, 2)) {
				return false;
			}
			i += 2;
		}
	}
	if ((s[0] == 'A' && separators != 1) || (s[0] != 'A' && separators)) {
		return false;
	}
	if (strchr("VGD", s[0]) && (n - end != 1 || s[end] != '-')) {
		return false;
	}
	return MultiByteToWideChar(
	               CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)n, NULL, 0) != 0;
}

/* Only the known headerless receipt syntax is eligible for archival. */
static bool inspect_legacy(
        HANDLE file, WfCopyJournalInfo *out, WfLegacyPending visit, void *ctx)
{
	LARGE_INTEGER zero = {0};
	DWORD bytes = (DWORD)out->bytes, got = 0;
	char *data = malloc(bytes);
	bool ok = true;

	if (!data) {
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return false;
	}
	if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN) ||
	        !ReadFile(file, data, bytes, &got, NULL)) {
		ok = false;
	} else if (got != bytes) {
		SetLastError(ERROR_READ_FAULT);
		ok = false;
	} else {
		const char *p = data, *end = data + bytes;
		while (p < end) {
			const char *nl = memchr(p, '\n', (size_t)(end - p));
			if (!nl) {
				break;
			}
			size_t len = (size_t)(nl - p);
			if (len && p[len - 1] == '\r') {
				len--;
			}
			if (!len || len > LINE_MAX_BYTES) {
				break;
			}
			size_t i = 0;
			while (i < len && (unsigned char)p[i] >= 32 &&
			        (unsigned char)p[i] != 127) {
				i++;
			}
			if (i != len || !receipt_valid(p, len)) {
				break;
			}
			p = nl + 1;
		}
		if (p == end) {
			WfLegacyJournalReport report;
			if (!wf_cj_legacy_pending(
			            data, bytes, &report, visit, ctx)) {
				SetLastError(ERROR_NOT_ENOUGH_MEMORY);
				ok = false;
			} else {
				out->records = report.lines;
				out->legacy_unresolved = report.unmatched +
				        report.unresolved_asides +
				        report.unresolved_created +
				        report.unresolved_intents;
				if (report.complete_proven) {
					out->format = WF_CJ_LEGACY_COMPLETE;
				}
				if (report.unmatched) {
					out->error = ERROR_BAD_FORMAT;
				}
			}
		}
	}
	DWORD error = ok ? 0 : GetLastError();
	free(data);
	SetLastError(error);
	return ok;
}

/* The lock is held by the caller. No paths in the contents are opened. */
static bool inspect_handle_history(
        HANDLE file, WfCopyJournalInfo *out, WfLegacyPending visit, void *ctx)
{
	LARGE_INTEGER zero = {0};
	char header[sizeof receipt_header - 1], buffer[4096],
	        line[LINE_MAX_BYTES];
	DWORD got = 0;
	size_t length = 0;
	if (!journal_size(file, &out->bytes)) {
		return false;
	}
	if (visit) {
		if (out->bytes > HISTORY_SCAN_BYTES - history_scanned) {
			SetLastError(ERROR_FILE_TOO_LARGE);
			return false;
		}
		history_scanned += out->bytes;
	}
	out->format = WF_CJ_EMPTY;
	if (!out->bytes) {
		return true;
	}
	if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN) ||
	        !ReadFile(file, header, sizeof header, &got, NULL)) {
		return false;
	}
	if (got != sizeof header ||
	        memcmp(header, receipt_header, sizeof header)) {
		out->format = WF_CJ_LEGACY;
		return inspect_legacy(file, out, visit, ctx);
	}
	out->format = WF_CJ_RECEIPTS;
	uint64_t consumed = got;
	while (consumed < out->bytes) {
		DWORD want = out->bytes - consumed < sizeof buffer
		        ? (DWORD)(out->bytes - consumed)
		        : sizeof buffer;
		if (!ReadFile(file, buffer, want, &got, NULL)) {
			return false;
		}
		if (got != want) {
			SetLastError(ERROR_READ_FAULT);
			return false;
		}
		consumed += got;
		for (DWORD i = 0; i < got; i++) {
			unsigned char c = (unsigned char)buffer[i];
			if (c == '\n') {
				if (!receipt_valid(line, length)) {
					goto invalid;
				}
				out->records++;
				length = 0;
			} else {
				if (c < 32 || c == 127 ||
				        length == sizeof line) {
					goto invalid;
				}
				line[length++] = (char)c;
			}
		}
	}
	if (length) {
		goto invalid;
	}
	return true;
invalid:
	out->format = WF_CJ_INVALID;
	SetLastError(ERROR_BAD_FORMAT);
	return false;
}

static bool inspect_handle(HANDLE file, WfCopyJournalInfo *out)
{
	return inspect_handle_history(file, out, NULL, NULL);
}

static bool inspect(
        const wchar_t *path, WfCopyJournalInfo *out, WfLegacyPending visit)
{
	WfCopyJournalInfo local = {0};
	wchar_t *extended = NULL;
	if (!out) {
		out = &local;
	}
	memset(out, 0, sizeof *out);
	out->format = WF_CJ_UNAVAILABLE;
	if (!path || wf_path_to_extended(path, &extended) != WF_OK) {
		out->error = ERROR_INVALID_NAME;
		return false;
	}
	HANDLE file = CreateFileW(extended, GENERIC_READ,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
	        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, NULL);
	DWORD open_error = file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
	free(extended);
	if (file == INVALID_HANDLE_VALUE) {
		out->error = open_error;
		if (open_error == ERROR_FILE_NOT_FOUND) {
			out->format = WF_CJ_MISSING;
		}
		return open_error == ERROR_FILE_NOT_FOUND;
	}
	bool locked = journal_lock(file);
	bool ok = locked && inspect_handle_history(file, out, visit, NULL);
	DWORD error = ok ? out->error : GetLastError();
	if (locked && !journal_unlock(file) && ok) {
		error = GetLastError();
		ok = false;
	}
	CloseHandle(file);
	if (!ok && error != ERROR_BAD_FORMAT) {
		out->format = WF_CJ_UNAVAILABLE;
	}
	out->error = error;
	return ok;
}

bool wf_cj_inspect(const wchar_t *path, WfCopyJournalInfo *out)
{
	return inspect(path, out, NULL);
}

static bool archive(const wchar_t *path, bool completed_only, DWORD *error)
{
	static const wchar_t suffix[] = L".legacy.bak";
	wchar_t *extended = NULL, *leaf;
	HANDLE parent = INVALID_HANDLE_VALUE, file = INVALID_HANDLE_VALUE;
	wchar_t *target = NULL;
	FILE_ATTRIBUTE_TAG_INFO attrs;
	WfCopyJournalInfo info = {0};
	size_t n, cap;
	bool ok = false;

	*error = ERROR_INVALID_NAME;
	if (!path || wf_path_to_extended(path, &extended) != WF_OK ||
	        !(leaf = wcsrchr(extended, L'\\')) || !leaf[1]) {
		goto done;
	}
	*leaf = L'\0';
	parent = CreateFileW(extended, FILE_READ_ATTRIBUTES,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
	        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
	        NULL);
	*leaf = L'\\';
	if (parent == INVALID_HANDLE_VALUE ||
	        !GetFileInformationByHandleEx(
	                parent, FileAttributeTagInfo, &attrs, sizeof attrs)) {
		goto os_error;
	}
	if (!(attrs.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
	        (attrs.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
		*error = ERROR_ACCESS_DENIED;
		goto done;
	}
	/* No cooperating reader or writer can retain an incompatible handle.
	 * The same handle proves the contents and performs the rename. */
	file = CreateFileW(extended, GENERIC_READ | DELETE, FILE_SHARE_READ,
	        NULL, OPEN_EXISTING,
	        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, NULL);
	if (file == INVALID_HANDLE_VALUE) {
		goto os_error;
	}
	if (!inspect_handle(file, &info)) {
		DWORD classify_error = GetLastError();
		if (completed_only ||
		        (classify_error != ERROR_BAD_FORMAT &&
		                classify_error != ERROR_FILE_TOO_LARGE)) {
			goto os_error;
		}
	}
	if ((completed_only && info.format != WF_CJ_LEGACY_COMPLETE) ||
	        info.format == WF_CJ_EMPTY || info.format == WF_CJ_RECEIPTS) {
		*error = ERROR_BAD_FORMAT;
		goto done;
	}
	n = wcslen(extended);
	cap = n + WF_ARRAY_LEN(suffix) + 4;
	target = calloc(cap, sizeof *target);
	if (!target) {
		*error = ERROR_NOT_ENOUGH_MEMORY;
		goto done;
	}
	for (unsigned i = 0; i < 100; i++) {
		if (i == 0) {
			swprintf(target, cap, L"%ls%ls", extended, suffix);
		} else {
			swprintf(
			        target, cap, L"%ls.legacy.%u.bak", extended, i);
		}
		if (wf_file_rename_noclobber(file, target, error)) {
			ok = true;
			*error = 0;
			break;
		}
		if (completed_only ||
		        (*error != ERROR_ALREADY_EXISTS &&
		                *error != ERROR_FILE_EXISTS)) {
			break;
		}
	}
	goto done;
os_error:
	*error = GetLastError();
done:
	if (file != INVALID_HANDLE_VALUE) {
		CloseHandle(file);
	}
	if (parent != INVALID_HANDLE_VALUE) {
		CloseHandle(parent);
	}
	free(target);
	free(extended);
	return ok;
}

bool wf_cj_archive_completed(const wchar_t *path, DWORD *error)
{
	return archive(path, true, error);
}

bool wf_cj_prepare(const wchar_t *path, DWORD *error)
{
	for (unsigned i = 0; i < 32; i++) {
		WfCopyJournalInfo info;
		bool inspected = wf_cj_inspect(path, &info);

		*error = info.error;
		if (inspected &&
		        (info.format == WF_CJ_MISSING ||
		                info.format == WF_CJ_EMPTY ||
		                info.format == WF_CJ_RECEIPTS)) {
			return true;
		}
		if (info.format == WF_CJ_LEGACY ||
		        info.format == WF_CJ_LEGACY_COMPLETE ||
		        info.format == WF_CJ_INVALID ||
		        *error == ERROR_FILE_TOO_LARGE) {
			if (archive(path, false, error)) {
				return true;
			}
		}
		if (*error != ERROR_SHARING_VIOLATION &&
		        *error != ERROR_LOCK_VIOLATION &&
		        *error != ERROR_FILE_NOT_FOUND &&
		        *error != ERROR_BAD_FORMAT) {
			break;
		}
		Sleep(10);
	}
	return false;
}

/* shortcut: bounded startup snapshot, widen only with a recovery index. */
#define HISTORY_MAX 256u
static struct
{
	struct
	{
		wchar_t *path;
		FILE_ID_INFO id;
		bool has_id;
	} items[HISTORY_MAX];
	size_t n;
	bool uncertain;
} history;

void wf_cj_history_uncertain(void)
{
	history.uncertain = true;
}

typedef NTSTATUS(NTAPI *HistoryNtOpen)(PHANDLE,
        ACCESS_MASK,
        POBJECT_ATTRIBUTES,
        PIO_STATUS_BLOCK,
        ULONG,
        ULONG);
typedef ULONG(WINAPI *HistoryNtError)(NTSTATUS);

static HANDLE history_open(const wchar_t *name, DWORD *error)
{
	HMODULE nt = GetModuleHandleW(L"ntdll.dll");
	FARPROC open_proc, error_proc;
	HistoryNtOpen open_nt;
	HistoryNtError translate;
	OBJECT_ATTRIBUTES attrs = {0};
	UNICODE_STRING view;
	IO_STATUS_BLOCK io;
	HANDLE file;
	size_t units = wcslen(name);

	*error = ERROR_NOT_SUPPORTED;
	if (!nt || units > USHRT_MAX / sizeof(wchar_t) ||
	        !(open_proc = GetProcAddress(nt, "NtOpenFile")) ||
	        !(error_proc = GetProcAddress(nt, "RtlNtStatusToDosError"))) {
		return INVALID_HANDLE_VALUE;
	}
	_Static_assert(sizeof open_nt == sizeof open_proc &&
	                sizeof translate == sizeof error_proc,
	        "function pointers share one representation on Windows");
	memcpy(&open_nt, &open_proc, sizeof open_nt);
	memcpy(&translate, &error_proc, sizeof translate);
	view.Length = (USHORT)(units * sizeof(wchar_t));
	view.MaximumLength = view.Length;
	view.Buffer = (PWSTR)(uintptr_t)name;
	attrs.Length = sizeof attrs;
	attrs.ObjectName = &view;
	/* OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE. */
	attrs.Attributes = 0x1040;
	NTSTATUS status =
	        open_nt(&file, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attrs, &io,
	                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                FILE_SYNCHRONOUS_IO_NONALERT);
	if (status < 0) {
		*error = translate(status);
		return INVALID_HANDLE_VALUE;
	}
	return file;
}

/* Use a local volume device name and refuse all reparses in one open. Receipt
 * paths cannot trigger network access, including through intermediate links. */
static wchar_t *history_path(const wchar_t *path)
{
	wchar_t *ext = NULL, *native = NULL, *result = NULL, *leaf;
	wchar_t device[256], drive[] = {0, L':', 0};
	static const wchar_t prefix[] = L"\\Device\\HarddiskVolume";
	WfCanonicalPath canonical = {0};
	HANDLE file = INVALID_HANDLE_VALUE;
	DWORD error;
	bool absent = false;
	size_t cap;

	if (wf_path_to_extended(path, &ext) != WF_OK || wcslen(ext) < 8 ||
	        wcsncmp(ext, L"\\\\?\\", 4) || ext[5] != L':' ||
	        ext[6] != L'\\' || wcschr(ext + 7, L':')) {
		goto done;
	}
	drive[0] = ext[4];
	if (!QueryDosDeviceW(drive, device, WF_ARRAY_LEN(device)) ||
	        wcsncmp(device, prefix, WF_ARRAY_LEN(prefix) - 1) ||
	        device[WF_ARRAY_LEN(prefix) - 1] == 0 ||
	        device[wcsspn(device + WF_ARRAY_LEN(prefix) - 1,
	                       L"0123456789") +
	                WF_ARRAY_LEN(prefix) - 1] != 0) {
		goto done;
	}
	cap = wcslen(device) + wcslen(ext + 6) + 1;
	native = calloc(cap, sizeof *native);
	if (!native || swprintf(native, cap, L"%ls%ls", device, ext + 6) < 0) {
		goto done;
	}
	leaf = wcsrchr(native, L'\\');
	if (!leaf || !leaf[1]) {
		goto done;
	}
	file = history_open(native, &error);
	if (file == INVALID_HANDLE_VALUE && error == ERROR_FILE_NOT_FOUND) {
		*leaf = L'\0';
		file = history_open(native, &error);
		absent = true;
	}
	if (file != INVALID_HANDLE_VALUE &&
	        wf_canonical_from_handle_weak_ok(file, &canonical, &error)) {
		if (absent) {
			(void)wf_path_join(canonical.path, leaf + 1, &result);
		} else {
			result = canonical.path;
			canonical.path = NULL;
		}
	}
done:
	if (file != INVALID_HANDLE_VALUE) {
		CloseHandle(file);
	}
	wf_canonical_free(&canonical);
	free(native);
	free(ext);
	return result;
}

static unsigned hex_digit(char c)
{
	return (unsigned)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
}

static void reserve(const char *path, size_t n, const char *id, bool has_id)
{
	char bytes[LINE_MAX_BYTES];
	wchar_t decoded[LINE_MAX_BYTES];
	size_t len = 0;

	if (!n || n >= sizeof bytes || history.n == HISTORY_MAX) {
		wf_cj_history_uncertain();
		return;
	}
	for (size_t i = 0; i < n; i++) {
		if (path[i] == '%') {
			if (n - i < 3) {
				wf_cj_history_uncertain();
				return;
			}
			bytes[len++] = (char)(hex_digit(path[i + 1]) * 16 +
			        hex_digit(path[i + 2]));
			i += 2;
		} else {
			bytes[len++] = path[i];
		}
	}
	int used = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes,
	        (int)len, decoded, WF_ARRAY_LEN(decoded) - 1);
	if (!used || memchr(bytes, 0, len)) {
		wf_cj_history_uncertain();
		return;
	}
	decoded[used] = 0;
	/* Extended paths do not normalize dot components. Never infer a scope
	 * from an ambiguous or non-local receipt name. */
	if (wcschr(decoded, L'/') || wcsstr(decoded, L"\\.\\") ||
	        wcsstr(decoded, L"\\..\\") || decoded[used - 1] == L'.' ||
	        decoded[used - 1] == L' ') {
		wf_cj_history_uncertain();
		return;
	}
	size_t at = history.n++;
	history.items[at].path = history_path(decoded);
	history.items[at].has_id = has_id;
	if (!history.items[at].path) {
		wf_cj_history_uncertain();
	}
	if (has_id) {
		FILE_ID_INFO *file = &history.items[at].id;
		file->VolumeSerialNumber = strtoull(id, NULL, 16);
		for (size_t i = 0; i < sizeof file->FileId.Identifier; i++) {
			file->FileId.Identifier[i] =
			        (BYTE)(hex_digit(id[17 + i * 2]) * 16 +
			                hex_digit(id[18 + i * 2]));
		}
	}
}

static void pending(
        void *ctx, char kind, const char *id, const char *path, size_t n)
{
	(void)ctx;
	if (kind == 'A') {
		const char *bar = memchr(path, '|', n);
		size_t before = (size_t)(bar - path);
		reserve(path, before, id, true);
		reserve(bar + 1, n - before - 1, id, true);
	} else {
		reserve(path, n, id, kind == 'C');
	}
}

static void load_history(const wchar_t *path, WfCopyJournalInfo *out)
{
	WfCopyJournalInfo info;
	bool ok = inspect(path, &info, pending);

	if (ok && info.format == WF_CJ_MISSING) {
		return;
	}
	if (info.format == WF_CJ_LEGACY && !info.legacy_unresolved &&
	        !info.error) {
		info.format = WF_CJ_INVALID;
		info.error = ERROR_BAD_FORMAT;
	}
	if (!ok || info.error) {
		wf_cj_history_uncertain();
	}
	if (info.format != WF_CJ_EMPTY &&
	        (info.format != WF_CJ_RECEIPTS || !ok)) {
		if (!out->error &&
		        (info.error || out->format != WF_CJ_LEGACY)) {
			out->format = info.format;
			out->error = info.error;
		}
		out->legacy_unresolved += info.legacy_unresolved;
	}
}

void wf_cj_history_load(
        const wchar_t *path, bool archives, WfCopyJournalInfo *out)
{
	wchar_t *name;
	size_t cap = wcslen(path) + 24;
	*out = (WfCopyJournalInfo){0};
	if (!archives) {
		load_history(path, out);
		return;
	}
	name = calloc(cap, sizeof *name);
	if (!name) {
		wf_cj_history_uncertain();
		out->format = WF_CJ_UNAVAILABLE;
		out->error = ERROR_NOT_ENOUGH_MEMORY;
		return;
	}
	for (unsigned i = 0; i < 100; i++) {
		if (i == 0) {
			swprintf(name, cap, L"%ls.legacy.bak", path);
		} else {
			swprintf(name, cap, L"%ls.legacy.%u.bak", path, i);
		}
		load_history(name, out);
	}
	free(name);
}

bool wf_cj_history_conflicts(
        const wchar_t *path, const FILE_ID_INFO *id, bool replacing)
{
	if (replacing && history.uncertain) {
		return true;
	}
	if (!history.n) {
		return false;
	}
	wchar_t *candidate = history_path(path);
	if (!candidate) {
		return true;
	}
	bool conflict = false;
	for (size_t i = 0; i < history.n && !conflict; i++) {
		const wchar_t *saved = history.items[i].path;
		if (id && history.items[i].has_id &&
		        id->VolumeSerialNumber ==
		                history.items[i].id.VolumeSerialNumber &&
		        !memcmp(&id->FileId, &history.items[i].id.FileId,
		                sizeof id->FileId)) {
			conflict = true;
		} else if (saved) {
			size_t a = wcslen(candidate), b = wcslen(saved);
			size_t common = a < b ? a : b;
			conflict = CSTR_EQUAL ==
			                CompareStringOrdinal(candidate,
			                        (int)common, saved, (int)common,
			                        TRUE) &&
			        (a == b ||
			                (a < b ? saved[a] : candidate[b]) ==
			                        L'\\');
		}
	}
	free(candidate);
	return conflict;
}

WfCopyJournal *wf_cj_open_why(
        const wchar_t *path, WfCopyJournalOpenWhy *why, DWORD *error)
{
	WfCopyJournal *j = calloc(1, sizeof *j);
	wchar_t *extended = NULL;
	FILETIME created, exited, kernel, user;
	WfCopyJournalInfo info = {0};
	WfCopyJournalOpenWhy reason = WF_CJ_OPEN_NOMEM;
	DWORD failed = 0;
	bool locked, ok;

	if (!j) {
		failed = ERROR_NOT_ENOUGH_MEMORY;
		goto fail_nothing_to_close;
	}
	j->file = INVALID_HANDLE_VALUE;
	j->pid = GetCurrentProcessId();
	if (!GetProcessTimes(
	            GetCurrentProcess(), &created, &exited, &kernel, &user)) {
		reason = WF_CJ_OPEN_PROCESS;
		failed = GetLastError();
		goto fail;
	}
	j->start = ((uint64_t)created.dwHighDateTime << 32) |
	        created.dwLowDateTime;
	if (!path) {
		*why = WF_CJ_OPEN_OK;
		*error = 0;
		return j;
	}
	if (wf_path_to_extended(path, &extended) != WF_OK) {
		reason = WF_CJ_OPEN_PATH;
		goto fail;
	}
	j->file = CreateFileW(extended,
	        GENERIC_READ | FILE_APPEND_DATA | SYNCHRONIZE,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
	        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
	                FILE_FLAG_WRITE_THROUGH,
	        NULL);
	failed = GetLastError(); /* before free() can change it */
	free(extended);
	if (j->file == INVALID_HANDLE_VALUE) {
		reason = WF_CJ_OPEN_FILE;
		goto fail;
	}
	locked = journal_lock(j->file);
	for (unsigned i = 0; !locked && i < 16; i++) {
		if (GetLastError() != ERROR_LOCK_VIOLATION) {
			break;
		}
		Sleep(10);
		locked = journal_lock(j->file);
	}
	if (!locked) {
		reason = WF_CJ_OPEN_LOCK;
		failed = GetLastError();
		goto fail;
	}
	ok = inspect_handle(j->file, &info);
	if (!ok) {
		reason = WF_CJ_OPEN_INSPECT;
		failed = GetLastError();
	} else if (info.format != WF_CJ_EMPTY &&
	        info.format != WF_CJ_RECEIPTS) {
		reason = WF_CJ_OPEN_FORMAT; /* kept as it is; not for append */
		ok = false;
	} else if (info.format == WF_CJ_EMPTY) {
		DWORD put = 0;

		ok = WriteFile(j->file, receipt_header,
		             sizeof receipt_header - 1, &put, NULL) &&
		        put == sizeof receipt_header - 1 &&
		        FlushFileBuffers(j->file);
		if (!ok) {
			reason = WF_CJ_OPEN_HEADER;
			failed = GetLastError();
		}
	}
	if (!journal_unlock(j->file) && ok) {
		reason = WF_CJ_OPEN_LOCK;
		failed = GetLastError();
		ok = false;
	}
	if (!ok) {
		goto fail;
	}
	*why = WF_CJ_OPEN_OK;
	*error = 0;
	return j;
fail:
	wf_cj_close(j); /* closes the handle only if it was opened */
fail_nothing_to_close:
	*why = reason;
	*error = failed;
	return NULL;
}

WfCopyJournal *wf_cj_open(const wchar_t *path)
{
	WfCopyJournalOpenWhy why;
	DWORD error;

	return wf_cj_open_why(path, &why, &error);
}

void wf_cj_close(WfCopyJournal *j)
{
	if (!j) {
		return;
	}
	if (j->file != INVALID_HANDLE_VALUE) {
		CloseHandle(j->file);
	}
	free(j);
}

static bool append_line(WfCopyJournal *j, const char *line, size_t n)
{
	if (!j || j->file == INVALID_HANDLE_VALUE) {
		return true;
	}
	if (j->failed) {
		return false;
	}
	if (!journal_lock(j->file)) {
		return false;
	}
	uint64_t size = 0;
	DWORD put = 0;
	char header[sizeof receipt_header - 1], last = 0;
	DWORD got = 0;
	LARGE_INTEGER position = {0};
	bool ok = journal_size(j->file, &size) && size >= sizeof header &&
	        n <= JOURNAL_MAX_BYTES - size &&
	        SetFilePointerEx(j->file, position, NULL, FILE_BEGIN) &&
	        ReadFile(j->file, header, sizeof header, &got, NULL) &&
	        got == sizeof header &&
	        !memcmp(header, receipt_header, sizeof header);
	if (ok) {
		position.QuadPart = (LONGLONG)size - 1;
		ok = SetFilePointerEx(j->file, position, NULL, FILE_BEGIN) &&
		        ReadFile(j->file, &last, 1, &got, NULL) && got == 1 &&
		        last == '\n';
	}
	if (ok) {
		ok = WriteFile(j->file, line, (DWORD)n, &put, NULL) &&
		        put == n && FlushFileBuffers(j->file);
	}
	DWORD error = ok ? 0 : GetLastError();
	if (!journal_unlock(j->file) && ok) {
		error = GetLastError();
		ok = false;
	}
	if (!ok) {
		j->failed = true;
	}
	if (!ok) {
		SetLastError(error ? error : ERROR_BAD_FORMAT);
	}
	return ok;
}

static void id_hex(const FILE_ID_INFO *id, char *out, size_t cap)
{
	size_t i;
	int n = snprintf(out, cap,
	        "%016llx:", (unsigned long long)id->VolumeSerialNumber);

	for (i = 0; i < 16 && (size_t)n + 2 < cap; i++) {
		n += snprintf(out + n, cap - (size_t)n, "%02x",
		        id->FileId.Identifier[i]);
	}
}

static bool path_utf8(const wchar_t *path, char *out, size_t cap)
{
	char raw[LINE_MAX_BYTES];
	int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1,
	        raw, sizeof raw, NULL, NULL);
	size_t used = 0;
	static const char hex[] = "0123456789ABCDEF";
	if (n <= 0) {
		return false;
	}
	for (int i = 0; i < n - 1; i++) {
		unsigned char c = (unsigned char)raw[i];
		size_t need = c < 32 || c == 127 || c == '%' ? 3 : 1;
		if (used >= cap || need >= cap - used) {
			return false;
		}
		if (need == 3) {
			out[used++] = '%';
			out[used++] = hex[c >> 4];
			out[used++] = hex[c & 15];
		} else {
			out[used++] = (char)c;
		}
	}
	out[used] = 0;
	return true;
}

static bool
record(WfCopyJournal *j, char kind, const wchar_t *path, const FILE_ID_INFO *id)
{
	char line[LINE_MAX_BYTES], idtext[64] = "-",
	                           utf8[LINE_MAX_BYTES - 200] = "-";
	int n;

	if (!j || INVALID_HANDLE_VALUE == j->file) {
		return true;
	}
	if (id) {
		id_hex(id, idtext, sizeof idtext);
	}
	if (path && !path_utf8(path, utf8, sizeof utf8)) {
		return false;
	}
	n = snprintf(line, sizeof line, "%c %lu %llx %s %s\n", kind,
	        (unsigned long)j->pid, (unsigned long long)j->start, idtext,
	        utf8);
	return n > 0 && (size_t)n < sizeof line &&
	        receipt_valid(line, (size_t)n - 1) &&
	        append_line(j, line, (size_t)n);
}

bool wf_cj_intent(WfCopyJournal *j, const wchar_t *tmp_path)
{
	return record(j, 'I', tmp_path, NULL);
}

bool wf_cj_created(
        WfCopyJournal *j, const wchar_t *tmp_path, const FILE_ID_INFO *id)
{
	return record(j, 'C', tmp_path, id);
}

/* The path field of an A record is "<dest>|<aside>" (no Windows path holds a
 * '|'). */
bool wf_cj_aside(WfCopyJournal *j,
        const wchar_t *dest,
        const wchar_t *aside,
        const FILE_ID_INFO *old_id)
{
	wchar_t both[LINE_MAX_BYTES / 4];

	if (!j || INVALID_HANDLE_VALUE == j->file) {
		return true;
	}
	if (swprintf(both, WF_ARRAY_LEN(both), L"%ls|%ls", dest, aside) < 0) {
		return false;
	}
	return record(j, 'A', both, old_id);
}

bool wf_cj_discard(WfCopyJournal *j, const FILE_ID_INFO *old_id)
{
	return record(j, 'D', NULL, old_id);
}

bool wf_cj_verified(WfCopyJournal *j, const FILE_ID_INFO *id)
{
	return record(j, 'V', NULL, id);
}

bool wf_cj_gone(WfCopyJournal *j, const FILE_ID_INFO *id)
{
	return record(j, 'G', NULL, id);
}

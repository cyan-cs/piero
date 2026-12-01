#include "wf_update_bundle_win.h"
#include "wf_update_checkpoint.h"

#include <aclapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "archive/wf_archive.h"
#include "base/wf_macro.h"
#include "fs/owned_delete.h"
#include "path/cwd_neutralize.h"
#include "path/wf_name.h"
#include "path/wf_path.h"

typedef struct
{
	const wchar_t *root;
	wchar_t *dirs[2];
	WfUpdateBundle *bundle;
	FILE_ID_INFO *prune_ids;
	HANDLE file;
	SECURITY_ATTRIBUTES security;
	unsigned mandatory;
	size_t files[3];
	bool create, failed;
} BundleRead;

static HANDLE open_plain(const wchar_t *path,
        bool directory,
        bool prune,
        SECURITY_ATTRIBUTES *security)
{
	FILE_ATTRIBUTE_TAG_INFO tag;
	FILE_STANDARD_INFO info;
	DWORD access = security ? GENERIC_WRITE : GENERIC_READ;
	HANDLE file = CreateFileW(path, access | (prune ? DELETE : 0),
	        FILE_SHARE_READ, security,
	        security ? CREATE_NEW : OPEN_EXISTING,
	        FILE_FLAG_OPEN_REPARSE_POINT |
	                (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),
	        NULL);
	if (file != INVALID_HANDLE_VALUE &&
	        (GetFileType(file) != FILE_TYPE_DISK ||
	                !GetFileInformationByHandleEx(
	                        file, FileAttributeTagInfo, &tag, sizeof tag) ||
	                (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
	                !GetFileInformationByHandleEx(
	                        file, FileStandardInfo, &info, sizeof info) ||
	                !!info.Directory != directory || info.DeletePending ||
	                (!directory && info.NumberOfLinks != 1))) {
		CloseHandle(file);
		file = INVALID_HANDLE_VALUE;
	}
	return file;
}

static WfExtractAct begin_file(void *ctx,
        const wchar_t *rel,
        uint64_t size,
        bool known,
        uint64_t mtime)
{
	static const wchar_t *const required[] = {L"piero.exe",
	        L"piero-path.exe", L"LICENSE", L"languages\\en.ini",
	        L"languages\\ja.ini"};
	BundleRead *b = ctx;
	const wchar_t *name = rel;
	wchar_t *path = NULL;
	size_t i, dir = 0;
	(void)mtime;
	for (i = 0; i < WF_ARRAY_LEN(required); i++) {
		if (!wcscmp(rel, required[i])) {
			if (b->mandatory & (1u << i)) {
				return WF_EX_ABORT;
			}
			b->mandatory |= 1u << i;
			break;
		}
	}
	if (i >= 3) {
		if (!wcsncmp(rel, L"languages\\", 10) &&
		        i < WF_ARRAY_LEN(required)) {
			dir = 1;
			name = rel + 10;
		} else if (!wcsncmp(rel, L"LICENSES\\", 9)) {
			dir = 2;
			name = rel + 9;
			size_t n = wcslen(name);
			if (n < 5 || wcscmp(name + n - 4, L".txt") ||
			        wcsspn(name,
			                L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijk"
			                L"lmnopqrstuvwxyz0123456789.-_") != n) {
				return WF_EX_ABORT;
			}
		} else {
			return WF_EX_ABORT;
		}
	}
	if (!known || wf_name_validate(name, wcslen(name), 255) != WF_NAME_OK ||
	        b->bundle->count >= WF_ARRAY_LEN(b->bundle->pins) ||
	        wf_path_join(dir ? b->dirs[dir - 1] : b->root, name, &path) !=
	                WF_OK) {
		return WF_EX_ABORT;
	}
	b->file = open_plain(path, false, b->prune_ids != NULL,
	        b->create ? &b->security : NULL);
	free(path);
	if (b->file == INVALID_HANDLE_VALUE) {
		return WF_EX_ABORT;
	}
	if (!b->create) {
		LARGE_INTEGER actual;
		if (!GetFileSizeEx(b->file, &actual) || actual.QuadPart < 0 ||
		        (uint64_t)actual.QuadPart != size ||
		        (b->prune_ids &&
		                !GetFileInformationByHandleEx(b->file,
		                        FileIdInfo,
		                        &b->prune_ids[b->bundle->count],
		                        sizeof(FILE_ID_INFO)))) {
			CloseHandle(b->file);
			b->file = INVALID_HANDLE_VALUE;
			return WF_EX_ABORT;
		}
	}
	b->files[dir]++;
	return WF_EX_CONTINUE;
}

static WfExtractAct file_data(void *ctx, const void *data, size_t size)
{
	BundleRead *b = ctx;
	if (b->create) {
		DWORD put;
		return size <= MAXDWORD &&
		                WriteFile(b->file, data, (DWORD)size, &put,
		                        NULL) &&
		                put == size
		        ? WF_EX_CONTINUE
		        : WF_EX_ABORT;
	}
	const uint8_t *src = data;
	while (size) {
		uint8_t content[8192];
		DWORD got,
		        n = size < sizeof content ? (DWORD)size
		                                  : sizeof content;
		if (!ReadFile(b->file, content, n, &got, NULL) || got != n ||
		        memcmp(content, src, n)) {
			return WF_EX_ABORT;
		}
		size -= n;
		src += n;
	}
	return WF_EX_CONTINUE;
}

static void end_file(void *ctx, bool complete)
{
	BundleRead *b = ctx;
	if (b->file == INVALID_HANDLE_VALUE) {
		return;
	}
	if (b->create || !complete) {
		b->failed |= !complete || !FlushFileBuffers(b->file);
		wf_update_checkpoint(L"during-extract");
		CloseHandle(b->file);
	} else {
		b->bundle->pins[b->bundle->count++] = b->file;
	}
	b->file = INVALID_HANDLE_VALUE;
}

static WfExtractAct directory(void *ctx, const wchar_t *rel, uint64_t time)
{
	(void)ctx;
	(void)time;
	return !wcscmp(rel, L"languages") || !wcscmp(rel, L"LICENSES")
	        ? WF_EX_CONTINUE
	        : WF_EX_ABORT;
}

static bool count_entries(const wchar_t *path, size_t expected)
{
	wchar_t *mask = NULL;
	WIN32_FIND_DATAW item;
	if (wf_path_join(path, L"*", &mask) != WF_OK) {
		return false;
	}
	HANDLE h = FindFirstFileW(mask, &item);
	free(mask);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	size_t count = 0;
	do {
		if (wcscmp(item.cFileName, L".") &&
		        wcscmp(item.cFileName, L"..")) {
			count++;
		}
	} while (count <= expected && FindNextFileW(h, &item));
	bool ok = count == expected && GetLastError() == ERROR_NO_MORE_FILES;
	FindClose(h);
	return ok;
}

static bool bundle_open(const wchar_t *zip,
        const wchar_t *root,
        bool create,
        FILE_ID_INFO *prune_ids,
        WfUpdateBundle *bundle)
{
	const wchar_t *selection[] = {L""};
	const wchar_t *names[] = {L"languages", L"LICENSES"};
	WfExtractLimits lim = {64u << 20, 256u << 20, 120, 16u << 10};
	WfExtractStats stats;
	BundleRead b = {.root = root,
	        .bundle = bundle,
	        .file = INVALID_HANDLE_VALUE,
	        .create = create,
	        .prune_ids = prune_ids};
	WfExtractSink sink = {.ctx = &b,
	        .dir = directory,
	        .file_begin = begin_file,
	        .file_data = file_data,
	        .file_end = end_file};
	bool ok = false;
	DWORD error;
	HANDLE h;
	PSECURITY_DESCRIPTOR sd = NULL;
	*bundle = (WfUpdateBundle){0};
	if (!create && GetFileAttributesW(root) == INVALID_FILE_ATTRIBUTES) {
		return false;
	}
	if (!wf_private_directory_open(root, create, &h, &error)) {
		return false;
	}
	bundle->pins[bundle->count++] = h;
	if (create) {
		ULARGE_INTEGER available;
		if (!GetDiskFreeSpaceExW(root, &available, NULL, NULL) ||
		        wf_archive_extract_measure(
		                zip, selection, 1, NULL, &stats) != WF_OK ||
		        stats.declared_bytes > available.QuadPart ||
		        GetSecurityInfo(h, SE_FILE_OBJECT,
		                OWNER_SECURITY_INFORMATION |
		                        DACL_SECURITY_INFORMATION,
		                NULL, NULL, NULL, NULL, &sd) != ERROR_SUCCESS) {
			goto done;
		}
		b.security =
		        (SECURITY_ATTRIBUTES){sizeof b.security, sd, FALSE};
	}
	for (size_t i = 0; i < WF_ARRAY_LEN(names); i++) {
		if (wf_path_join(root, names[i], &b.dirs[i]) != WF_OK ||
		        (create && !CreateDirectoryW(b.dirs[i], &b.security))) {
			goto done;
		}
		h = open_plain(b.dirs[i], true, false, NULL);
		if (h == INVALID_HANDLE_VALUE) {
			goto done;
		}
		bundle->pins[bundle->count++] = h;
	}
	ok = WF_OK ==
	                wf_archive_extract(
	                        zip, selection, 1, &lim, &sink, NULL, &stats) &&
	        !b.failed && !stats.issues && !stats.unplaced &&
	        b.mandatory == 31 && b.files[2] &&
	        count_entries(root, b.files[0] + 2) &&
	        count_entries(b.dirs[0], b.files[1]) &&
	        count_entries(b.dirs[1], b.files[2]);
done:
	if (b.file != INVALID_HANDLE_VALUE) {
		CloseHandle(b.file);
	}
	free(b.dirs[0]);
	free(b.dirs[1]);
	if (sd) {
		LocalFree(sd);
	}
	if (!ok || create) {
		wf_update_bundle_close(bundle);
	}
	return ok;
}

bool wf_update_bundle_open(const wchar_t *zip,
        const wchar_t *root,
        bool create,
        WfUpdateBundle *bundle)
{
	return bundle_open(zip, root, create, NULL, bundle);
}

bool wf_update_bundle_prune(const wchar_t *zip, const wchar_t *root)
{
	WfUpdateBundle bundle;
	FILE_ID_INFO ids[WF_ARRAY_LEN(bundle.pins)];
	if (!bundle_open(zip, root, false, ids, &bundle)) {
		return false;
	}
	bool ok = true;
	/* The root and its two immediate directories precede the file pins. */
	while (bundle.count > 3) {
		HANDLE file = bundle.pins[--bundle.count];
		bool removed =
		        wf_owned_delete_update_file(file, &ids[bundle.count]);
		CloseHandle(file);
		if (!removed) {
			ok = false;
			break;
		}
		wf_update_checkpoint(L"during-prune");
	}
	wf_update_bundle_close(&bundle);
	return ok;
}

void wf_update_bundle_close(WfUpdateBundle *bundle)
{
	while (bundle->count) {
		CloseHandle(bundle->pins[--bundle->count]);
	}
}

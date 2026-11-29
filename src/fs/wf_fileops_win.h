#ifndef WF_FILEOPS_WIN_H
#define WF_FILEOPS_WIN_H

#include <windows.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WF_FILE_STREAM_MAX 16u
#define WF_FILE_STREAM_BYTES_MAX (1u << 20)

typedef struct
{
	wchar_t name[MAX_PATH + 36];
	uint64_t size;
} WfFileStream;

typedef struct
{
	WfFileStream v[WF_FILE_STREAM_MAX];
	size_t n;
} WfFileStreams;

typedef enum
{
	WF_FILE_STREAMS_OK,
	WF_FILE_STREAMS_ERROR,
	WF_FILE_STREAMS_LIMIT
} WfFileStreamsResult;

/* Success describes a complete list of named streams. Only the initial query
 * can report that a volume does not support streams. */
static inline WfFileStreamsResult wf_file_streams(const wchar_t *path,
        WfFileStreams *out,
        bool allow_not_supported,
        DWORD *error)
{
	WIN32_FIND_STREAM_DATA data;
	HANDLE f = FindFirstStreamW(path, FindStreamInfoStandard, &data, 0);

	out->n = 0;
	if (INVALID_HANDLE_VALUE == f) {
		*error = GetLastError();
		if (ERROR_HANDLE_EOF == *error ||
		        ERROR_INVALID_PARAMETER == *error ||
		        (allow_not_supported &&
		                ERROR_NOT_SUPPORTED == *error)) {
			*error = 0;
			return WF_FILE_STREAMS_OK;
		}
		return WF_FILE_STREAMS_ERROR;
	}
	do {
		if (!wcscmp(data.cStreamName, L"::$DATA")) {
			continue;
		}
		if (out->n == WF_FILE_STREAM_MAX ||
		        (uint64_t)data.StreamSize.QuadPart >
		                WF_FILE_STREAM_BYTES_MAX) {
			*error = ERROR_NOT_SUPPORTED;
			FindClose(f);
			return WF_FILE_STREAMS_LIMIT;
		}
		WfFileStream *item = &out->v[out->n++];
		wcscpy_s(item->name, MAX_PATH + 36, data.cStreamName);
		item->size = (uint64_t)data.StreamSize.QuadPart;
	} while (FindNextStreamW(f, &data));
	*error = GetLastError();
	FindClose(f);
	if (ERROR_HANDLE_EOF != *error) {
		return WF_FILE_STREAMS_ERROR;
	}
	*error = 0;
	return WF_FILE_STREAMS_OK;
}

/* Rename the open object, leaving any object at the destination intact. */
static inline bool wf_file_rename_noclobber(
        HANDLE h, const wchar_t *target, DWORD *error)
{
	size_t len = wcslen(target);
	size_t bytes;
	FILE_RENAME_INFO *info;
	bool ok;

	if (len > (MAXDWORD - sizeof *info) / sizeof(wchar_t)) {
		*error = ERROR_FILENAME_EXCED_RANGE;
		return false;
	}
	bytes = len * sizeof(wchar_t);
	info = calloc(1, sizeof *info + bytes);
	if (!info) {
		*error = ERROR_NOT_ENOUGH_MEMORY;
		return false;
	}
	info->ReplaceIfExists = FALSE;
	info->RootDirectory = NULL;
	info->FileNameLength = (DWORD)bytes;
	memcpy(info->FileName, target, bytes);
	ok = SetFileInformationByHandle(h, FileRenameInfo, info,
	             (DWORD)(sizeof *info + bytes)) != 0;
	if (!ok) {
		*error = GetLastError();
	}
	free(info);
	return ok;
}

#endif

#include <windows.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "../src/xfer/wf_copyjournal_win.h"
#include "../tools/p0/p0_lab.h"
#include "wf_test.h"
#include "wf_test_crash.h"

static bool write_bytes(const wchar_t *path, const char *bytes, DWORD size)
{
	/* Fixture writes can coexist with readers that allow writes. */
	HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
	        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	DWORD put = 0;
	if (file == INVALID_HANDLE_VALUE) {
		printf("fixture open failed: Win32 %lu\n", GetLastError());
		return false;
	}
	bool ok = WriteFile(file, bytes, size, &put, NULL) && put == size;
	if (!ok) {
		printf("fixture write failed: Win32 %lu (%lu of %lu bytes)\n",
		        GetLastError(), put, size);
	}
	CloseHandle(file);
	return ok;
}

static bool same_bytes(const wchar_t *path, const char *bytes, DWORD size)
{
	char buffer[1024];
	DWORD got = 0;
	HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
	        OPEN_EXISTING, 0, NULL);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool ok = ReadFile(file, buffer, sizeof buffer, &got, NULL) &&
	        got == size && !memcmp(buffer, bytes, size);
	CloseHandle(file);
	return ok;
}

static bool no_source_after_archive(const wchar_t *path)
{
	WfCopyJournalInfo info;
	return wf_cj_inspect(path, &info) && info.format == WF_CJ_MISSING;
}

/* Every path is inside a newly manifested scratch area. Receipts may describe
 * that victim, but neither legacy nor current records may authorize mutation. */
int wmain(int argc, wchar_t **argv)
{
	if (argc == 4 && !wcscmp(argv[1], L"--archive-child")) {
		DWORD error;
		if (!wf_cj_prepare(argv[2], &error)) {
			return 2;
		}
		wf_test_crash_boundary(argv[3]);
		return 2;
	}
	if (argc == 3 && !wcscmp(argv[1], L"--prepare-child")) {
		DWORD error;
		if (!wf_cj_prepare(argv[2], &error)) {
			return 2;
		}
		WfCopyJournal *writer = wf_cj_open(argv[2]);
		if (!writer) {
			return 3;
		}
		wf_cj_close(writer);
		return 0;
	}
	P0Lab lab = {0};
	wchar_t log[1024], victim[1024], link[1024], backup[1024];
	char legacy[4096], utf8[3072], idtext[64];
	FILE_ID_INFO id = {0};
	WfCopyJournalInfo info;
	const char *records[] = {legacy, "PIERO-COPY-RECEIPTS 3\n",
	        "PIERO-COPY-RECEIPTS 2\nI 1 1 - x\n",
	        "PIERO-COPY-RECEIPTS 2\nI 1 1 - x",
	        "PIERO-COPY-RECEIPTS 2\nI 1 1 - bad%XZ\n",
	        "PIERO-COPY-RECEIPTS 2\nI 1 1 - \xff\n",
	        "PIERO-COPY-RECEIPTS 2\nX 1 1 - x\n",
	        ("PIERO-COPY-RECEIPTS 2\nA 1 1 "
	         "0000000000000000:00000000000000000000000000000000 x\n")};
	const bool valid[] = {
	        true, true, true, false, false, false, false, false};
	CHECK(p0_lab_open(&lab, "receipt-inventory", 1));
	if (!lab.area) {
		return 1;
	}
	CHECK(p0_lab_path(&lab, L"receipts.txt", log, 1024));
	CHECK(p0_lab_path(&lab, L"victim.txt", victim, 1024));
	CHECK(p0_lab_path(&lab, L"alias.txt", link, 1024));
	CHECK(p0_lab_path(&lab, L"receipts.txt.legacy.bak", backup, 1024));
	if (wf_test_failures) {
		p0_lab_close(&lab, 1);
		return 1;
	}
	CHECK(wf_cj_inspect(log, &info) && info.format == WF_CJ_MISSING);
	CHECK(write_bytes(victim, "PRESERVE", 8));
	HANDLE owned = CreateFileW(victim, GENERIC_READ, FILE_SHARE_READ, NULL,
	        OPEN_EXISTING, 0, NULL);
	CHECK(owned != INVALID_HANDLE_VALUE);
	if (owned != INVALID_HANDLE_VALUE) {
		CHECK(GetFileInformationByHandleEx(
		        owned, FileIdInfo, &id, sizeof id));
		CloseHandle(owned);
	}
	CHECK(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, victim, -1,
	              utf8, sizeof utf8, NULL, NULL) > 0);
	if (wf_test_failures) {
		p0_lab_close(&lab, 1);
		return 1;
	}
	int n = snprintf(idtext, sizeof idtext,
	        "%016llx:", (unsigned long long)id.VolumeSerialNumber);
	for (size_t i = 0; i < 16; i++) {
		n += snprintf(idtext + n, sizeof idtext - (size_t)n, "%02x",
		        id.FileId.Identifier[i]);
	}
	CHECK(snprintf(legacy, sizeof legacy, "C 0 0 %s %s\n", idtext, utf8) >
	        0);
	for (size_t i = 0; i < sizeof records / sizeof records[0]; i++) {
		wchar_t sample[1024], leaf[32];
		CHECK(swprintf(leaf, sizeof leaf / sizeof *leaf,
		              L"inventory-%zu.txt", i) > 0);
		if (!p0_lab_path(&lab, leaf, sample,
		            sizeof sample / sizeof *sample)) {
			CHECK_FAIL("inventory sample path");
			break;
		}
		DWORD size = (DWORD)strlen(records[i]);
		CHECK(write_bytes(sample, records[i], size));
		CHECK(wf_cj_inspect(sample, &info) == valid[i]);
		if (!valid[i]) {
			CHECK(info.format == WF_CJ_INVALID);
		}
		CHECK(same_bytes(sample, records[i], size));
		CHECK(same_bytes(victim, "PRESERVE", 8));
		WfCopyJournal *journal = wf_cj_open(sample);
		CHECK((journal != NULL) == (i == 2));
		wf_cj_close(journal);
		CHECK(same_bytes(sample, records[i], size));
	}
	CHECK(write_bytes(log, "", 0));
	WfCopyJournal *journal = wf_cj_open(log);
	CHECK(journal != NULL);
	if (journal) {
		CHECK(wf_cj_intent(journal, victim));
		CHECK(wf_cj_created(journal, victim, &id));
		CHECK(wf_cj_aside(journal, victim, victim, &id));
		CHECK(wf_cj_discard(journal, &id));
		CHECK(wf_cj_verified(journal, &id));
		CHECK(wf_cj_gone(journal, &id));
		wf_cj_close(journal);
		CHECK(wf_cj_inspect(log, &info));
		CHECK(info.format == WF_CJ_RECEIPTS && info.records == 6);
		CHECK(same_bytes(victim, "PRESERVE", 8));
	}
	/* A second name for the log is rejected without changing either name. */
	CHECK(CreateHardLinkW(link, log, NULL));
	CHECK(!wf_cj_inspect(log, &info));
	CHECK(info.format == WF_CJ_UNAVAILABLE &&
	        info.error == ERROR_ACCESS_DENIED);
	journal = wf_cj_open(log);
	CHECK(journal == NULL);
	wf_cj_close(journal);
	CHECK(DeleteFileW(link));
	HANDLE file = CreateFileW(log, GENERIC_READ | GENERIC_WRITE,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
	        NULL);
	CHECK(file != INVALID_HANDLE_VALUE);
	if (file != INVALID_HANDLE_VALUE) {
		OVERLAPPED lock = {0};
		CHECK(LockFileEx(
		        file, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, 0, &lock));
		CHECK(!wf_cj_inspect(log, &info));
		CHECK(info.error == ERROR_LOCK_VIOLATION);
		CHECK(UnlockFileEx(file, 0, MAXDWORD, 0, &lock));
		LARGE_INTEGER end;
		end.QuadPart = (16LL << 20) + 1;
		CHECK(SetFilePointerEx(file, end, NULL, FILE_BEGIN));
		CHECK(SetEndOfFile(file));
		CloseHandle(file);
		CHECK(!wf_cj_inspect(log, &info));
		CHECK(info.error == ERROR_FILE_TOO_LARGE);
	}
	CHECK(same_bytes(victim, "PRESERVE", 8));
	DWORD error;
	CHECK(!wf_cj_archive_completed(log, &error));
	wchar_t foreign[1024], foreign_backup[1024];
	const char unknown[] = "PIERO-COPY-RECEIPTS 99\nopaque bytes\n";
	CHECK(p0_lab_path(&lab, L"foreign.txt", foreign, 1024));
	CHECK(p0_lab_path(
	        &lab, L"foreign.txt.legacy.bak", foreign_backup, 1024));
	CHECK(write_bytes(foreign, unknown, sizeof unknown - 1));
	CHECK(wf_cj_prepare(foreign, &error));
	CHECK(same_bytes(foreign_backup, unknown, sizeof unknown - 1));
	int bytes = snprintf(legacy, sizeof legacy,
	        "I 100 1 - %s\nC 100 1 %s %s\nG 101 1 %s -\n", utf8, idtext,
	        utf8, idtext);
	HANDLE reader = CreateFileW(log, GENERIC_READ,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
	        NULL);
	CHECK(reader != INVALID_HANDLE_VALUE);
	CHECK(bytes > 0 && write_bytes(log, legacy, (DWORD)bytes));
	if (reader != INVALID_HANDLE_VALUE) {
		CloseHandle(reader);
	}
	CHECK(wf_cj_inspect(log, &info) && info.format == WF_CJ_LEGACY &&
	        info.legacy_unresolved != 0);
	CHECK(!wf_cj_archive_completed(log, &error) &&
	        error == ERROR_BAD_FORMAT);
	CHECK(same_bytes(log, legacy, (DWORD)bytes));
	bytes = snprintf(legacy, sizeof legacy,
	        "I 100 1 - %s\nC 100 1 %s %s\nG 100 1 %s -\n", utf8, idtext,
	        utf8, idtext);
	CHECK(bytes > 0 && write_bytes(log, legacy, (DWORD)bytes));
	CHECK(wf_cj_inspect(log, &info) &&
	        info.format == WF_CJ_LEGACY_COMPLETE);
	/* A live writer prevents a rename, including between proof and archival. */
	HANDLE writer = CreateFileW(log, GENERIC_WRITE,
	        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
	        NULL);
	CHECK(writer != INVALID_HANDLE_VALUE);
	if (writer != INVALID_HANDLE_VALUE) {
		CHECK(!wf_cj_archive_completed(log, &error) &&
		        error == ERROR_SHARING_VIOLATION);
		CloseHandle(writer);
	}
	wchar_t exe[1024], command[2400], event[96];
	DWORD exe_n = GetModuleFileNameW(NULL, exe, 1024);
	CHECK(exe_n != 0 && exe_n < 1024);
	if (exe_n != 0 && exe_n < 1024) {
		swprintf(event, 96, L"Local\\piero-archive-crash-%lu",
		        GetCurrentProcessId());
		swprintf(command, 2400,
		        L"\"%ls\" --archive-child \"%ls\" \"%ls\"", exe, log,
		        event);
		CHECK(wf_test_crash_run(
		        exe, command, event, no_source_after_archive, log));
	}
	CHECK(same_bytes(backup, legacy, (DWORD)bytes));
	/* A restart after the atomic rename can open a fresh current inventory. */
	CHECK(wf_cj_inspect(log, &info) && info.format == WF_CJ_MISSING);
	journal = wf_cj_open(log);
	CHECK(journal != NULL);
	wf_cj_close(journal);
	CHECK(wf_cj_inspect(log, &info) && info.format == WF_CJ_RECEIPTS);
	CHECK(!wf_cj_archive_completed(log, &error) &&
	        error == ERROR_BAD_FORMAT);
	CHECK(write_bytes(log, legacy, (DWORD)bytes));
	CHECK(!wf_cj_archive_completed(log, &error));
	CHECK(same_bytes(log, legacy, (DWORD)bytes));
	CHECK(same_bytes(backup, legacy, (DWORD)bytes));
	CHECK(same_bytes(victim, "PRESERVE", 8));

	/* Two processes can encounter the same damaged inventory. Neither can
	 * replace the older archive and both can proceed after one rename. */
	const char damaged[] = "PIERO-COPY-RECEIPTS 2\nI 1 1 - torn";
	CHECK(write_bytes(log, damaged, sizeof damaged - 1));
	PROCESS_INFORMATION children[2] = {0};
	for (size_t i = 0; i < 2; i++) {
		STARTUPINFOW si = {.cb = sizeof si};
		swprintf(command, 2400, L"\"%ls\" --prepare-child \"%ls\"", exe,
		        log);
		CHECK(CreateProcessW(exe, command, NULL, NULL, FALSE,
		        CREATE_NO_WINDOW, NULL, NULL, &si, &children[i]));
	}
	for (size_t i = 0; i < 2; i++) {
		if (children[i].hProcess) {
			DWORD result = STILL_ACTIVE;
			DWORD wait =
			        WaitForSingleObject(children[i].hProcess, 5000);
			if (wait != WAIT_OBJECT_0) {
				TerminateProcess(children[i].hProcess, 2);
				WaitForSingleObject(children[i].hProcess, 5000);
			}
			CHECK(wait == WAIT_OBJECT_0 &&
			        GetExitCodeProcess(
			                children[i].hProcess, &result) &&
			        0 == result);
			CloseHandle(children[i].hThread);
			CloseHandle(children[i].hProcess);
		}
	}
	wchar_t second[1024];
	CHECK(p0_lab_path(&lab, L"receipts.txt.legacy.1.bak", second, 1024));
	CHECK(same_bytes(second, damaged, sizeof damaged - 1));
	CHECK(same_bytes(backup, legacy, (DWORD)bytes));
	journal = wf_cj_open(log);
	CHECK(journal != NULL && wf_cj_intent(journal, victim));
	wf_cj_close(journal);
	CHECK(wf_cj_inspect(log, &info) && info.format == WF_CJ_RECEIPTS &&
	        info.records == 1);
	CHECK(0 == p0_lab_close(&lab, 1));
	return TEST_RESULT();
}

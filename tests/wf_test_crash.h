#ifndef WF_TEST_CRASH_H
#define WF_TEST_CRASH_H

#include <windows.h>
#include <stdbool.h>

#include "wf_test.h"

#define WF_TEST_CRASH_EXIT 99u
#define WF_TEST_CRASH_TIMEOUT 15000u

static inline void wf_test_crash_boundary(const wchar_t *name)
{
	HANDLE reached = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);

	if (!reached || !SetEvent(reached)) {
		ExitProcess(98);
	}
	CloseHandle(reached);
	Sleep(INFINITE);
}

/* The child parks at the boundary. A premature exit or timeout is a failure. */
static inline bool wf_test_crash_run(const wchar_t *exe,
        wchar_t *command,
        const wchar_t *event_name,
        bool (*at_boundary)(const wchar_t *),
        const wchar_t *path)
{
	STARTUPINFOW startup = {0};
	PROCESS_INFORMATION child = {0};
	DWORD exit_code = 0;
	HANDLE reached = CreateEventW(NULL, TRUE, FALSE, event_name);
	DWORD event_error = GetLastError();
	bool ok = false;

	startup.cb = sizeof startup;
	if (reached && event_error != ERROR_ALREADY_EXISTS &&
	        CreateProcessW(exe, command, NULL, NULL, FALSE,
	                CREATE_NO_WINDOW, NULL, NULL, &startup, &child)) {
		HANDLE wait_for[] = {child.hProcess, reached};
		bool arrived = WAIT_OBJECT_0 + 1 ==
		        WaitForMultipleObjects(
		                2, wait_for, FALSE, WF_TEST_CRASH_TIMEOUT);

		bool observed = arrived && (!at_boundary || at_boundary(path));
		BOOL killed =
		        TerminateProcess(child.hProcess, WF_TEST_CRASH_EXIT);
		DWORD stopped = WaitForSingleObject(
		        child.hProcess, WF_TEST_CRASH_TIMEOUT);
		BOOL queried = GetExitCodeProcess(child.hProcess, &exit_code);

		ok = observed && killed && stopped == WAIT_OBJECT_0 &&
		        queried && exit_code == WF_TEST_CRASH_EXIT;
		CloseHandle(child.hThread);
		CloseHandle(child.hProcess);
	}
	if (reached) {
		CloseHandle(reached);
	}
	return ok;
}

#endif

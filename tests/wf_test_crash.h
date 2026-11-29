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

static inline void wf_test_child_trace(
        const char *phase, ULONGLONG start, DWORD win32, DWORD exit_code)
{
	printf("COPYCHILD phase=%s elapsed_ms=%llu win32=%lu exit=%lu\n", phase,
	        GetTickCount64() - start, win32, exit_code);
	fflush(stdout);
}

/* Park at the boundary, with a job that also cleans up if the parent dies. */
static inline bool wf_test_crash_run(const wchar_t *exe,
        wchar_t *command,
        const wchar_t *event_name,
        bool (*at_boundary)(const wchar_t *),
        const wchar_t *path)
{
	STARTUPINFOW startup = {0};
	PROCESS_INFORMATION child = {0};
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
	ULONGLONG start = GetTickCount64();
	DWORD exit_code = STILL_ACTIVE;
	HANDLE reached = CreateEventW(NULL, TRUE, FALSE, event_name);
	DWORD event_error = GetLastError();
	HANDLE job = NULL;
	bool ok = false;
	bool invalid_run = true;

	startup.cb = sizeof startup;
	limits.BasicLimitInformation.LimitFlags =
	        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	wf_test_child_trace("start", start, 0, exit_code);
	if (!reached || event_error == ERROR_ALREADY_EXISTS) {
		wf_test_child_trace(
		        "event_failed", start, event_error, exit_code);
	} else if (!(job = CreateJobObjectW(NULL, NULL)) ||
	        !SetInformationJobObject(job, JobObjectExtendedLimitInformation,
	                &limits, sizeof limits) ||
	        !CreateProcessW(exe, command, NULL, NULL, FALSE,
	                CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL,
	                &startup, &child)) {
		wf_test_child_trace(
		        "start_failed", start, GetLastError(), exit_code);
	} else if (!AssignProcessToJobObject(job, child.hProcess) ||
	        ResumeThread(child.hThread) == (DWORD)-1) {
		wf_test_child_trace(
		        "start_failed", start, GetLastError(), exit_code);
		TerminateProcess(child.hProcess, WF_TEST_CRASH_EXIT);
		WaitForSingleObject(child.hProcess, WF_TEST_CRASH_TIMEOUT);
	} else {
		HANDLE wait_for[] = {child.hProcess, reached};
		wf_test_child_trace("started", start, 0, exit_code);
		DWORD wait = WaitForMultipleObjects(
		        2, wait_for, FALSE, WF_TEST_CRASH_TIMEOUT);
		DWORD error = wait == WAIT_FAILED ? GetLastError()
		        : wait == WAIT_TIMEOUT    ? ERROR_TIMEOUT
		                                  : 0;
		bool arrived = wait == WAIT_OBJECT_0 + 1;
		if (wait == WAIT_OBJECT_0 &&
		        !GetExitCodeProcess(child.hProcess, &exit_code)) {
			error = GetLastError();
		}
		wf_test_child_trace(arrived ? "boundary" : "boundary_failed",
		        start, error, exit_code);

		bool observed = arrived && (!at_boundary || at_boundary(path));
		BOOL killed =
		        TerminateProcess(child.hProcess, WF_TEST_CRASH_EXIT);
		error = killed ? 0 : GetLastError();
		wf_test_child_trace("terminate", start, error, exit_code);
		DWORD stopped = WaitForSingleObject(
		        child.hProcess, WF_TEST_CRASH_TIMEOUT);
		error = stopped == WAIT_FAILED    ? GetLastError()
		        : stopped == WAIT_TIMEOUT ? ERROR_TIMEOUT
		                                  : 0;
		BOOL queried = stopped == WAIT_OBJECT_0 &&
		        GetExitCodeProcess(child.hProcess, &exit_code);
		if (stopped == WAIT_OBJECT_0 && !queried) {
			error = GetLastError();
		}
		wf_test_child_trace(queried ? "exit" : "exit_failed", start,
		        error, exit_code);
		ok = observed && killed && queried &&
		        exit_code == WF_TEST_CRASH_EXIT;
		invalid_run = (wait != WAIT_OBJECT_0 && !arrived) || !queried ||
		        (arrived && !killed) ||
		        (wait == WAIT_OBJECT_0 && exit_code != 0);
	}
	if (job) {
		CloseHandle(job);
	}
	if (child.hProcess) {
		CloseHandle(child.hThread);
		CloseHandle(child.hProcess);
	}
	if (reached) {
		CloseHandle(reached);
	}
	if (invalid_run) {
		/* A fixture supervisor error cannot count as killing a mutant. */
		exit(2);
	}
	return ok;
}

#endif

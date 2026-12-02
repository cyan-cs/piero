/* Runs the real handoff in a disposable state folder. Trust is supplied only
 * by this test executable; the CNG tests cover the product's verifier. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config/wf_config_win.h"
#include "config/wf_config_save_win.h"
#include "path/cwd_neutralize.h"
#include "update/wf_update_apply_win.h"
#include "update/wf_update_checkpoint.h"
#include "update/wf_update_signature_win.h"
#include "update/wf_update_stage_win.h"

#define wf_update_has_keys fixture_unused_has_keys
#define wf_update_manifest_verify fixture_unused_manifest_verify
#include "../src/update/wf_update_signature_win.c"
#undef wf_update_has_keys
#undef wf_update_manifest_verify

bool wf_update_has_keys(void)
{
	return true;
}

void wf_update_checkpoint(const wchar_t *name)
{
	wchar_t expected[64];
	DWORD n = GetEnvironmentVariableW(L"PIERO_FIXTURE_CRASH", expected, 64);
	if (n && n < 64 && !wcscmp(expected, name)) {
		TerminateProcess(GetCurrentProcess(), 77);
		abort();
	}
}

static void marker(const wchar_t *variable, unsigned long value)
{
	wchar_t path[1024];
	DWORD count = GetEnvironmentVariableW(variable, path, 1024);
	FILE *output = NULL;
	if (count && count < 1024 && !_wfopen_s(&output, path, L"wb")) {
		fprintf(output, "%lu\n", value);
		fclose(output);
	}
}

void wf_update_checkpoint_process(const wchar_t *name, HANDLE process)
{
	wchar_t pid[32], path[1024];
	DWORD n =
	        GetEnvironmentVariableW(L"PIERO_FIXTURE_OBSERVER_PID", pid, 32);
	DWORD m = GetEnvironmentVariableW(
	        L"PIERO_FIXTURE_OBSERVER_HANDLE", path, 1024);
	if (n && n < 32 && m && m < 1024) {
		HANDLE target = OpenProcess(
		        PROCESS_DUP_HANDLE, FALSE, wcstoul(pid, NULL, 10));
		if (target) {
			HANDLE duplicate;
			FILE *f = NULL;
			if (DuplicateHandle(GetCurrentProcess(), process,
			            target, &duplicate,
			            SYNCHRONIZE |
			                    PROCESS_QUERY_LIMITED_INFORMATION,
			            FALSE, 0) &&
			        !_wfopen_s(&f, path, L"wb")) {
				fprintf(f, "%llu\n",
				        (unsigned long long)(uintptr_t)
				                duplicate);
				fclose(f);
			}
			CloseHandle(target);
		}
	}
	wf_update_checkpoint(name);
}

bool wf_update_manifest_verify(const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out)
{
	if (GetEnvironmentVariableW(L"PIERO_FIXTURE_PIN", NULL, 0)) {
		return wf_update_verify_fixture(data, size, signature,
		        signature_size, current, tag, out);
	}
	return signature_size == 64 && *(const uint8_t *)signature == 0x5a &&
	        wf_update_manifest_parse(data, size, current, tag, out);
}

int wmain(int argc, wchar_t **argv)
{
	wchar_t image[1024];
	DWORD n = GetModuleFileNameW(NULL, image, 1024);
	const wchar_t *name = n && n < 1024 ? wcsrchr(image, L'\\') : NULL;
	if (name && !wcscmp(name + 1, L"piero.exe") &&
	        wcsstr(image, L"\\updates\\image-")) {
		bool probe = argc == 3 && !wcscmp(argv[1], L"--piero-probe");
		if (probe) {
			return GetEnvironmentVariableW(
			               L"PIERO_FIXTURE_BAD_PROBE", NULL, 0)
			        ? 3
			        : 0;
		}
		puts("activated fixture");
		marker(L"PIERO_FIXTURE_STARTED", GetCurrentProcessId());
		HANDLE ready = wf_update_restart_event(argc, argv);
		if (ready) {
			wchar_t delay[16];
			DWORD count = GetEnvironmentVariableW(
			        L"PIERO_FIXTURE_RESTART_DELAY", delay,
			        ARRAYSIZE(delay));
			if (count && count < ARRAYSIZE(delay)) {
				Sleep(wcstoul(
				        delay, NULL, 10)); /* injected delay */
			}
			if (GetEnvironmentVariableW(
			            L"PIERO_FIXTURE_NO_READY", NULL, 0)) {
				Sleep(INFINITE); /* the updater must stop this child */
			}
			if (GetEnvironmentVariableW(
			            L"PIERO_FIXTURE_EXIT_WITHOUT_READY", NULL,
			            0)) {
				return 0;
			}
		}
		wchar_t config[1024];
		DWORD length = GetEnvironmentVariableW(
		        L"PIERO_FIXTURE_MIGRATE", config, 1024);
		if (length && length < 1024) {
			FILE *f = NULL;
			if (_wfopen_s(&f, config, L"wb")) {
				return 4;
			}
			fputs("[meta]\nschema_version = 2\n[updates]\nenabled "
			      "= true\n"
			      "[new_section]\nvalue = retained\n",
			        f);
			fclose(f);
			return 3;
		}
		if (GetEnvironmentVariableW(
		            L"PIERO_FIXTURE_BAD_RESTART", NULL, 0)) {
			return 3;
		}
		if (ready) {
			marker(L"PIERO_FIXTURE_READY", GetCurrentProcessId());
			bool signalled = SetEvent(ready) != 0;
			CloseHandle(ready);
			return signalled ? 0 : 4;
		}
		return 0;
	}
	int rc;
	if (argc == 3 && !wcscmp(argv[1], L"--fixture-legacy-config")) {
		WfConfig c;
		WfConfigFile file;
		WfConfigSaveResult saved;
		WfConfigReport report;
		DWORD error;
		const WfIniSet change = {"appearance", "theme", "ace"};
		wf_config_init(&c);
		bool ok = wf_config_read(&c, argv[2], false, NULL, NULL,
		                  &report, &error) == WF_OK &&
		        c.schema_version == 2 && c.updates_blocked &&
		        !c.update_checks;
		wf_config_dispose(&c);
		if (!ok || wf_config_file_open(&file, argv[2]) != WF_OK) {
			return 4;
		}
		ok = wf_config_file_save(&file, &change, 1, &saved) ==
		        WF_E_ACCESS;
		wf_config_file_close(&file);
		return ok ? 0 : 4;
	}
	if (wf_update_dispatch(argc, argv, &rc)) {
		marker(L"PIERO_FIXTURE_DONE", (unsigned long)rc);
		return rc;
	}
	wchar_t *state = NULL;
	DWORD error;
	HANDLE pin;
	if (wf_startup_state_path(L"LOCALAPPDATA", L"", &state, NULL, &error) !=
	                WF_OK ||
	        !wf_private_directory_open(state, false, &pin, &error)) {
		free(state);
		return 3;
	}
	rc = 3;
	if (argc == 2 && !wcscmp(argv[1], L"--init")) {
		HANDLE h = wf_update_instance_lock(state, false);
		if (h != INVALID_HANDLE_VALUE) {
			rc = wf_update_apply_result(state) !=
			        WF_UPDATE_APPLY_NONE;
			CloseHandle(h);
		}
	} else if (argc == 2 && !wcscmp(argv[1], L"--fixture-download")) {
		const WfUpdateAsset asset = {.size = 3,
		        .sha256 = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf,
		                0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22,
		                0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a,
		                0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15,
		                0xad}};
		WfUpdateStage stage;
		if (wf_update_stage_open(&stage, state, "v98.0.0",
		            WF_UPDATE_PORTABLE, asset.size)) {
			DWORD written;
			if (WriteFile(stage.file, "abc", 3, &written, NULL) &&
			        written == 3 &&
			        wf_update_stage_publish(
			                &stage, &asset, NULL, NULL)) {
				rc = 0;
			}
			wf_update_stage_close(&stage);
		}
	} else if (argc == 4 && !wcscmp(argv[1], L"--proof")) {
		char tag[64], data[1024];
		uint8_t sig[64] = {0x5a};
		FILE *input = NULL;
		if (!_wfopen_s(&input, argv[3], L"rb")) {
			size_t size = fread(data, 1, sizeof data, input);
			if (feof(input) && !ferror(input) &&
			        WideCharToMultiByte(CP_UTF8,
			                WC_ERR_INVALID_CHARS, argv[2], -1, tag,
			                sizeof tag, NULL, NULL) &&
			        wf_update_save_proof(
			                state, tag, data, size, sig)) {
				rc = 0;
			}
			fclose(input);
		}
	} else if (argc == 4 && !wcscmp(argv[1], L"--schedule")) {
		HANDLE h = wf_update_instance_lock(state, false);
		char tag[64];
		if (h != INVALID_HANDLE_VALUE) {
			if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
			            argv[2], -1, tag, sizeof tag, NULL, NULL) &&
			        wf_update_schedule(tag,
			                !wcscmp(argv[3], L"restart"),
			                !wcscmp(argv[3], L"installer"))) {
				rc = 0;
			}
			CloseHandle(h);
		}
	} else if (argc == 3 && !wcscmp(argv[1], L"--fixture-lock")) {
		HANDLE lock = wf_update_instance_lock(
		        state, !wcscmp(argv[2], L"exclusive"));
		if (lock != INVALID_HANDLE_VALUE) {
			puts("locked");
			fflush(stdout);
			rc = getchar() == '\n' ? 0 : 3;
			CloseHandle(lock);
		}
	} else if (argc == 2 && !wcscmp(argv[1], L"--forward")) {
		HANDLE lock = wf_update_instance_lock(state, false);
		if (lock == INVALID_HANDLE_VALUE) {
			rc = 3;
		} else if (wf_update_forward(state, NULL, &rc)) {
			puts("forwarded fixture");
		} else {
			puts("original fixture");
			rc = 0;
		}
		if (lock != INVALID_HANDLE_VALUE) {
			CloseHandle(lock);
		}
	}
	CloseHandle(pin);
	free(state);
	return rc;
}

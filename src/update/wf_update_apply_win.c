#include "wf_update_apply_win.h"

#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/wf_macro.h"
#include "base/wf_slotfile.h"
#include "config/wf_config_win.h"
#include "path/cwd_neutralize.h"
#include "path/wf_canonical_win.h"
#include "path/wf_path.h"
#include "wf_update_bundle_win.h"
#include "wf_update_checkpoint.h"
#include "wf_update_signature_win.h"
#include "wf_update_stage_win.h"
#include "wf_version.h"

#define PROOF_MAGIC "PIERO-UPDATE-PROOF 1"
#define ACTIVE_MAGIC "PIERO-UPDATE-ACTIVE 1"
#define RESULT_MAGIC "PIERO-UPDATE-RESULT 1"
#define WIDE_INNER(s) L##s
#define WIDE(s) WIDE_INNER(s)

typedef struct
{
	uint32_t size;
	uint8_t signature[64];
	char manifest[WF_UPDATE_MANIFEST_MAX];
} Proof;

typedef struct
{
	char tag[64];
	wchar_t slot[23];
} Active;

static bool valid_tag(const char *tag)
{
	return tag && tag[0] == 'v' && wf_update_newer("0.0.0-0", tag);
}

static wchar_t *update_root(const wchar_t *state, HANDLE *pin)
{
	wchar_t *dir = NULL;
	HANDLE base;
	DWORD error;
	if (!state || !wf_private_directory_open(state, false, &base, &error)) {
		return NULL;
	}
	bool ok = wf_path_join(state, L"updates", &dir) == WF_OK &&
	        wf_private_directory_open(dir, false, pin, &error);
	CloseHandle(base);
	if (!ok) {
		free(dir);
		return NULL;
	}
	return dir;
}

static bool slot_paths(
        const wchar_t *root, const wchar_t *stem, wchar_t *paths[2])
{
	wchar_t name[112];
	for (unsigned i = 0; i < 2; i++) {
		if (swprintf(name, WF_ARRAY_LEN(name), L"%ls.%u", stem, i) <
		                0 ||
		        wf_path_join(root, name, &paths[i]) != WF_OK) {
			return false;
		}
	}
	return true;
}

static bool proof_paths(const wchar_t *root, const char *tag, wchar_t *paths[2])
{
	wchar_t stem[96];
	return valid_tag(tag) &&
	        swprintf(stem, WF_ARRAY_LEN(stem), L"%hs.proof", tag) >= 0 &&
	        slot_paths(root, stem, paths);
}

bool wf_update_save_proof(const wchar_t *state,
        const char *tag,
        const void *data,
        size_t size,
        const uint8_t signature[64])
{
	HANDLE pin;
	wchar_t *dir = update_root(state, &pin), *paths[2] = {0};
	if (!dir) {
		return false;
	}
	Proof proof = {0};
	bool ok = size && size <= sizeof proof.manifest &&
	        proof_paths(dir, tag, paths);
	if (ok) {
		proof.size = (uint32_t)size;
		memcpy(proof.signature, signature, sizeof proof.signature);
		memcpy(proof.manifest, data, size);
		const wchar_t *names[2] = {paths[0], paths[1]};
		ok = WF_OK ==
		        wf_slotfile_write(names, PROOF_MAGIC, NULL, NULL,
		                &proof, sizeof proof, sizeof proof);
	}
	free(paths[0]);
	free(paths[1]);
	free(dir);
	CloseHandle(pin);
	return ok;
}

static HANDLE asset_handle(const wchar_t *root,
        const char *tag,
        const char *asset,
        const WfUpdateAsset *expected,
        wchar_t **path,
        bool (*cancel)(void *),
        void *ctx)
{
	wchar_t leaf[112];
	if (!valid_tag(tag) ||
	        swprintf(leaf, WF_ARRAY_LEN(leaf), L"%hs-%hs", tag, asset) <
	                0 ||
	        wf_path_join(root, leaf, path) != WF_OK) {
		return INVALID_HANDLE_VALUE;
	}
	HANDLE h = CreateFileW(*path, GENERIC_READ, FILE_SHARE_READ, NULL,
	        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (h != INVALID_HANDLE_VALUE &&
	        !wf_update_asset_matches(h, expected, cancel, ctx)) {
		CloseHandle(h);
		h = INVALID_HANDLE_VALUE;
	}
	return h;
}

bool wf_update_cached(const wchar_t *state,
        const char *tag,
        const char *asset,
        const WfUpdateAsset *expected,
        bool (*cancel)(void *),
        void *ctx)
{
	HANDLE pin;
	wchar_t *root = update_root(state, &pin), *path = NULL;
	if (!root) {
		return false;
	}
	HANDLE h = asset_handle(root, tag, asset, expected, &path, cancel, ctx);
	if (h != INVALID_HANDLE_VALUE) {
		CloseHandle(h);
	}
	CloseHandle(pin);
	free(root);
	free(path);
	return h != INVALID_HANDLE_VALUE;
}

static HANDLE verified_asset(const wchar_t *root,
        const char *tag,
        const char *current,
        bool installer,
        wchar_t **path)
{
	wchar_t *paths[2] = {0};
	WfSlotFile slots[2] = {0};
	HANDLE h = INVALID_HANDLE_VALUE;
	if (proof_paths(root, tag, paths)) {
		for (size_t i = 0; i < 2; i++) {
			wf_slotfile_read(paths[i], PROOF_MAGIC, sizeof(Proof),
			        &slots[i]);
		}
		int pick = wf_slotfile_pick(&slots[0], &slots[1]);
		for (int k = 0; k < 2 && pick >= 0; k++, pick = 1 - pick) {
			Proof p;
			WfUpdateManifest manifest;
			if (!slots[pick].whole ||
			        slots[pick].body_n != sizeof p) {
				continue;
			}
			memcpy(&p, slots[pick].body, sizeof p);
			wf_update_checkpoint(L"before-verify");
			if (p.size <= sizeof p.manifest &&
			        wf_update_manifest_verify(p.manifest, p.size,
			                p.signature, sizeof p.signature,
			                current, tag, &manifest)) {
				wf_update_checkpoint(L"after-signature");
				h = asset_handle(root, tag,
				        installer ? WF_UPDATE_INSTALLER
				                  : WF_UPDATE_PORTABLE,
				        installer ? &manifest.installer
				                  : &manifest.portable,
				        path, NULL, NULL);
				if (h != INVALID_HANDLE_VALUE) {
					wf_update_checkpoint(L"after-hash");
				}
				break;
			}
		}
	}
	for (size_t i = 0; i < 2; i++) {
		wf_slotfile_free(&slots[i]);
		free(paths[i]);
	}
	return h;
}

HANDLE wf_update_instance_lock(const wchar_t *state, bool exclusive)
{
	HANDLE pin, h = INVALID_HANDLE_VALUE;
	wchar_t *path = NULL;
	DWORD error;
	if (!state || !wf_private_directory_open(state, false, &pin, &error)) {
		return h;
	}
	if (wf_path_join(state, L"update-running.lock", &path) == WF_OK) {
		h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
		        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
		        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	}
	if (h != INVALID_HANDLE_VALUE) {
		FILE_ATTRIBUTE_TAG_INFO tag;
		FILE_STANDARD_INFO info;
		OVERLAPPED offset = {0};
		if (!GetFileInformationByHandleEx(
		            h, FileAttributeTagInfo, &tag, sizeof tag) ||
		        (tag.FileAttributes &
		                (FILE_ATTRIBUTE_REPARSE_POINT |
		                        FILE_ATTRIBUTE_DIRECTORY)) ||
		        !GetFileInformationByHandleEx(
		                h, FileStandardInfo, &info, sizeof info) ||
		        info.NumberOfLinks != 1 || info.DeletePending ||
		        !LockFileEx(h,
		                LOCKFILE_FAIL_IMMEDIATELY |
		                        (exclusive ? LOCKFILE_EXCLUSIVE_LOCK
		                                   : 0),
		                0, 1, 0, &offset)) {
			CloseHandle(h);
			h = INVALID_HANDLE_VALUE;
		}
	}
	free(path);
	CloseHandle(pin);
	return h;
}

static bool module_path(wchar_t path[32768])
{
	DWORD n = GetModuleFileNameW(NULL, path, 32768);
	return n && n < 32768;
}

static bool image_id(const wchar_t *path, FILE_ID_INFO *id)
{
	FILE_ATTRIBUTE_TAG_INFO tag;
	FILE_STANDARD_INFO info;
	HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
	        NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool ok = GetFileInformationByHandleEx(
	                  h, FileAttributeTagInfo, &tag, sizeof tag) &&
	        !(tag.FileAttributes &
	                (FILE_ATTRIBUTE_REPARSE_POINT |
	                        FILE_ATTRIBUTE_DIRECTORY)) &&
	        GetFileInformationByHandleEx(
	                h, FileStandardInfo, &info, sizeof info) &&
	        info.NumberOfLinks == 1 && !info.DeletePending &&
	        GetFileInformationByHandleEx(h, FileIdInfo, id, sizeof *id);
	CloseHandle(h);
	return ok;
}

static bool image_anchor(const wchar_t *path, wchar_t out[64])
{
	FILE_ID_INFO id;
	if (!image_id(path, &id)) {
		return false;
	}
	swprintf(
	        out, 64, L"%016llx", (unsigned long long)id.VolumeSerialNumber);
	for (size_t i = 0; i < sizeof id.FileId.Identifier; i++) {
		swprintf(out + 16 + i * 2, 3, L"%02x",
		        (unsigned)id.FileId.Identifier[i]);
	}
	return true;
}

static bool scope(const wchar_t *root, wchar_t out[64])
{
	wchar_t path[32768];
	if (!module_path(path)) {
		return false;
	}
	size_t n = wcslen(root);
	/* Only a payload under our private update root inherits the launch anchor. */
	if (!_wcsnicmp(path, root, n) && path[n] == L'\\') {
		DWORD m = GetEnvironmentVariableW(
		        L"PIERO_UPDATE_ANCHOR", out, 64);
		if (m == 48 && wcsspn(out, L"0123456789abcdef") == m) {
			return true;
		}
	}
	return image_anchor(path, out);
}

static bool registered_scope(const wchar_t *anchor)
{
	static const wchar_t key[] =
	        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
	        L"{B7B46C82-F7C6-49B5-83BB-CE2C9A6C902D}_is1";
	wchar_t folder[32768], installed[64], *path = NULL;
	DWORD bytes = sizeof folder;
	bool ok = RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation",
	                  RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, folder,
	                  &bytes) == ERROR_SUCCESS &&
	        wcslen(folder) >= 3 && folder[1] == L':' &&
	        folder[2] == L'\\' &&
	        wf_path_join(folder, L"piero.exe", &path) == WF_OK &&
	        image_anchor(path, installed) && !wcscmp(installed, anchor);
	free(path);
	return ok;
}

bool wf_update_is_installed(const wchar_t *state)
{
	HANDLE pin;
	wchar_t *root = update_root(state, &pin), anchor[64];
	if (!root) {
		return false;
	}
	bool installed = scope(root, anchor) && registered_scope(anchor);
	CloseHandle(pin);
	free(root);
	return installed;
}

static bool launch(const wchar_t *exe,
        wchar_t *cmd,
        const wchar_t *cwd,
        HANDLE inherited,
        PROCESS_INFORMATION *process,
        DWORD flags)
{
	STARTUPINFOEXW start = {0};
	SIZE_T bytes = 0;
	start.StartupInfo.cb =
	        inherited ? sizeof start : sizeof start.StartupInfo;
	if (inherited) {
		InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
		start.lpAttributeList = malloc(bytes);
		if (!start.lpAttributeList ||
		        !InitializeProcThreadAttributeList(
		                start.lpAttributeList, 1, 0, &bytes)) {
			free(start.lpAttributeList);
			return false;
		}
		if (!UpdateProcThreadAttribute(start.lpAttributeList, 0,
		            PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited,
		            sizeof inherited, NULL, NULL)) {
			DeleteProcThreadAttributeList(start.lpAttributeList);
			free(start.lpAttributeList);
			return false;
		}
		flags |= EXTENDED_STARTUPINFO_PRESENT;
	}
	bool ok = CreateProcessW(exe, cmd, NULL, NULL, inherited != NULL, flags,
	                  NULL, cwd, &start.StartupInfo, process) != 0;
	if (start.lpAttributeList) {
		DeleteProcThreadAttributeList(start.lpAttributeList);
		free(start.lpAttributeList);
	}
	return ok;
}

bool wf_update_schedule(const char *tag, bool restart, bool installer)
{
	wchar_t exe[32768], cmd[256];
	HANDLE parent;
	PROCESS_INFORMATION process;
	if (!valid_tag(tag) || !module_path(exe) ||
	        !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
	                GetCurrentProcess(), &parent,
	                SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE,
	                0)) {
		return false;
	}
	swprintf(cmd, WF_ARRAY_LEN(cmd), L"piero --piero-apply %llx %hs %u %u",
	        (unsigned long long)(uintptr_t)parent, tag, restart ? 1u : 0u,
	        installer ? 1u : 0u);
	bool ok = launch(exe, cmd, NULL, parent, &process, 0);
	CloseHandle(parent);
	if (ok) {
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
	}
	return ok;
}

static bool active_paths(
        const wchar_t *root, wchar_t anchor[64], wchar_t *paths[2])
{
	return scope(root, anchor) && slot_paths(root, anchor, paths);
}

static bool result_paths(
        const wchar_t *root, const wchar_t *anchor, wchar_t *paths[2])
{
	wchar_t stem[64];
	return swprintf(stem, WF_ARRAY_LEN(stem), L"%ls.result", anchor) >= 0 &&
	        slot_paths(root, stem, paths);
}

static void write_result(
        const wchar_t *root, const wchar_t *anchor, WfUpdateApplyResult result)
{
	wchar_t *paths[2] = {0};
	if (result_paths(root, anchor, paths)) {
		const wchar_t *names[] = {paths[0], paths[1]};
		uint8_t value = (uint8_t)result;
		wf_slotfile_write(
		        names, RESULT_MAGIC, NULL, NULL, &value, 1, 1);
	}
	free(paths[0]);
	free(paths[1]);
}

WfUpdateApplyResult wf_update_apply_result(const wchar_t *state)
{
	HANDLE pin;
	wchar_t *root = update_root(state, &pin), *paths[2] = {0}, anchor[64];
	WfUpdateApplyResult result = WF_UPDATE_APPLY_NONE;
	if (root && scope(root, anchor) && result_paths(root, anchor, paths)) {
		WfSlotFile slots[2] = {0};
		for (size_t i = 0; i < 2; i++) {
			wf_slotfile_read(paths[i], RESULT_MAGIC, 1, &slots[i]);
		}
		int i = wf_slotfile_pick(&slots[0], &slots[1]);
		if (i >= 0 && slots[i].body_n == 1 &&
		        (unsigned char)slots[i].body[0] <=
		                WF_UPDATE_APPLY_ROLLED_BACK) {
			result = (WfUpdateApplyResult)slots[i].body[0];
		}
		wf_slotfile_free(&slots[0]);
		wf_slotfile_free(&slots[1]);
	}
	if (root) {
		CloseHandle(pin);
	}
	free(root);
	free(paths[0]);
	free(paths[1]);
	return result;
}

static bool last_active(
        const wchar_t *const paths[2], Active *out, Active *older)
{
	WfSlotFile slots[2] = {0};
	for (size_t i = 0; i < 2; i++) {
		wf_slotfile_read(
		        paths[i], ACTIVE_MAGIC, sizeof *out, &slots[i]);
	}
	int i = wf_slotfile_pick(&slots[0], &slots[1]);
	bool ok = i >= 0 && slots[i].body_n == sizeof *out;
	if (ok) {
		memcpy(out, slots[i].body, sizeof *out);
		if (older && slots[1 - i].whole &&
		        slots[1 - i].body_n == sizeof *older) {
			memcpy(older, slots[1 - i].body, sizeof *older);
		}
	}
	wf_slotfile_free(&slots[0]);
	wf_slotfile_free(&slots[1]);
	return ok;
}

static bool rollback(const wchar_t *state,
        const wchar_t *root,
        const wchar_t *anchor,
        const wchar_t *const paths[2],
        const Active *failed,
        const Active *previous)
{
	HANDLE lock = wf_update_instance_lock(state, true);
	if (lock == INVALID_HANDLE_VALUE) {
		return false;
	}
	Active active;
	wf_update_checkpoint(L"before-rollback");
	bool ok = last_active(paths, &active, NULL) &&
	        !memcmp(&active, failed, sizeof active) &&
	        wf_slotfile_write(paths, ACTIVE_MAGIC, NULL, NULL, previous,
	                sizeof *previous, sizeof *previous) == WF_OK;
	if (ok) {
		wf_update_checkpoint(L"after-rollback");
		write_result(root, anchor, WF_UPDATE_APPLY_ROLLED_BACK);
	}
	CloseHandle(lock);
	return ok;
}

static bool image_slot_valid(const Active *a)
{
	return a->slot[22] == 0 && !wcsncmp(a->slot, L"image-", 6) &&
	        wcsspn(a->slot + 6, L"0123456789abcdef") == 16;
}

static bool staged_path(const wchar_t *root, const Active *a, wchar_t **path)
{
	return image_slot_valid(a) &&
	        wf_path_join(root, a->slot, path) == WF_OK;
}

static bool unreferenced_image(const wchar_t *root, const Active *retired)
{
	wchar_t *pattern = NULL;
	if (wf_path_join(root, L"*", &pattern) != WF_OK) {
		return false;
	}
	WIN32_FIND_DATAW item;
	HANDLE dir = FindFirstFileW(pattern, &item);
	free(pattern);
	if (dir == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool ok = true;
	do {
		const wchar_t *name = item.cFileName;
		if (wcsspn(name, L"0123456789abcdef") != 48 ||
		        (wcscmp(name + 48, L".0") &&
		                wcscmp(name + 48, L".1"))) {
			continue;
		}
		wchar_t *path = NULL;
		WfSlotFile slot = {0};
		Active a;
		if (!(item.dwFileAttributes &
		            (FILE_ATTRIBUTE_REPARSE_POINT |
		                    FILE_ATTRIBUTE_DIRECTORY)) &&
		        wf_path_join(root, name, &path) == WF_OK) {
			wf_slotfile_read(path, ACTIVE_MAGIC, sizeof a, &slot);
		}
		ok = slot.whole && slot.body_n == sizeof a;
		if (ok) {
			memcpy(&a, slot.body, sizeof a);
			ok = (!a.tag[0] && !a.slot[0]) ||
			        (!a.tag[63] && valid_tag(a.tag) &&
			                image_slot_valid(&a) &&
			                wcscmp(a.slot, retired->slot));
		}
		free(path);
		wf_slotfile_free(&slot);
	} while (ok && FindNextFileW(dir, &item));
	ok = ok && GetLastError() == ERROR_NO_MORE_FILES;
	FindClose(dir);
	return ok;
}

static bool cached_image(const wchar_t *root, const Active *a, bool prune)
{
	wchar_t *image = NULL, *zip = NULL;
	bool ok = false;
	if (!a->tag[63] && valid_tag(a->tag) && staged_path(root, a, &image)) {
		HANDLE h = verified_asset(root, a->tag, "0.0.0-0", false, &zip);
		if (h != INVALID_HANDLE_VALUE) {
			if (prune) {
				ok = wf_update_bundle_prune(zip, image);
			} else {
				WfUpdateBundle bundle;
				ok = wf_update_bundle_open(
				        zip, image, false, &bundle);
				wf_update_bundle_close(&bundle);
			}
			CloseHandle(h);
		}
	}
	free(image);
	free(zip);
	return ok;
}

static bool probe(const wchar_t *exe, const wchar_t *root, const char *tag)
{
	wchar_t cmd[160];
	PROCESS_INFORMATION process;
	DWORD code;
	swprintf(cmd, WF_ARRAY_LEN(cmd), L"piero --piero-probe %hs", tag);
	if (!launch(exe, cmd, root, NULL, &process, CREATE_NO_WINDOW)) {
		return false;
	}
	DWORD wait = WaitForSingleObject(process.hProcess, 10000);
	if (wait != WAIT_OBJECT_0) {
		TerminateProcess(process.hProcess, 3);
	}
	bool ok = wait == WAIT_OBJECT_0 &&
	        GetExitCodeProcess(process.hProcess, &code) && !code;
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return ok;
}

static bool stage_installer(const wchar_t *root,
        const wchar_t *anchor,
        const char *tag,
        const wchar_t *image)
{
	wchar_t *path = NULL, *cmd = NULL;
	HANDLE dir = INVALID_HANDLE_VALUE;
	HANDLE file = verified_asset(root, tag, WF_VERSION, true, &path);
	PROCESS_INFORMATION process;
	DWORD error, code;
	bool ok = false;
	if (file != INVALID_HANDLE_VALUE && registered_scope(anchor) &&
	        wf_private_directory_open(image, true, &dir, &error)) {
		size_t cap = wcslen(path) + wcslen(image) + 128;
		cmd = malloc(cap * sizeof *cmd);
		if (cmd &&
		        swprintf(cmd, cap,
		                L"\"%ls\" /PIEROSTAGE=1 /SP- /VERYSILENT "
		                L"/SUPPRESSMSGBOXES /NORESTART /DIR=\"%ls\"",
		                path, image) >= 0 &&
		        launch(path, cmd, root, NULL, &process, 0)) {
			wf_update_checkpoint_process(
			        L"installer-started", process.hProcess);
			ok = WaitForSingleObject(process.hProcess, 180000) ==
			                WAIT_OBJECT_0 &&
			        GetExitCodeProcess(process.hProcess, &code) &&
			        code == 0 && registered_scope(anchor);
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
			wf_update_checkpoint(L"installer-ended");
		}
	}
	if (dir != INVALID_HANDLE_VALUE) {
		CloseHandle(dir);
	}
	if (file != INVALID_HANDLE_VALUE) {
		CloseHandle(file);
	}
	free(cmd);
	free(path);
	return ok;
}

HANDLE wf_update_restart_event(int argc, wchar_t **argv)
{
	wchar_t *end;
	DWORD flags;
	if (argc != 3 || wcscmp(argv[1], L"--piero-restart") || !*argv[2] ||
	        wcsspn(argv[2], L"0123456789abcdef") != wcslen(argv[2])) {
		return NULL;
	}
	unsigned long long value = _wcstoui64(argv[2], &end, 16);
	HANDLE event = (HANDLE)(uintptr_t)value;
	return !*end && value && value <= UINTPTR_MAX &&
	                GetHandleInformation(event, &flags) &&
	                (flags & HANDLE_FLAG_INHERIT) &&
	                SetHandleInformation(event, HANDLE_FLAG_INHERIT, 0)
	        ? event
	        : NULL;
}

static bool restart_image(const wchar_t *exe,
        const wchar_t *image,
        const wchar_t *anchor,
        bool *stopped)
{
	SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
	HANDLE event = CreateEventW(&inherit, TRUE, FALSE, NULL);
	PROCESS_INFORMATION process;
	wchar_t cmd[64];
	bool ready = false;

	*stopped = true;
	if (!event) {
		return false;
	}
	swprintf(cmd, WF_ARRAY_LEN(cmd), L"piero --piero-restart %llx",
	        (unsigned long long)(uintptr_t)event);
	if (SetEnvironmentVariableW(L"PIERO_UPDATE_ANCHOR", anchor) &&
	        launch(exe, cmd, image, event, &process, CREATE_NEW_CONSOLE)) {
		HANDLE waits[] = {event, process.hProcess};
		CloseHandle(process.hThread);
		wf_update_checkpoint_process(
		        L"restart-created", process.hProcess);
		DWORD wait = WaitForMultipleObjects(2, waits, FALSE, 10000);
		ready = wait == WAIT_OBJECT_0;
		if (!ready && wait != WAIT_OBJECT_0 + 1) {
			(void)TerminateProcess(process.hProcess, 3);
			*stopped = WaitForSingleObject(process.hProcess,
			                   5000) == WAIT_OBJECT_0;
		}
		CloseHandle(process.hProcess);
	}
	CloseHandle(event);
	return ready;
}

static int apply(const char *tag, bool restart, bool installer)
{
	wchar_t *state = NULL, *root = NULL, *zip = NULL, *image = NULL,
	        *exe = NULL;
	wchar_t anchor[64], *slots[2] = {0};
	const wchar_t *names[2] = {0};
	HANDLE lock = INVALID_HANDLE_VALUE, pin = INVALID_HANDLE_VALUE,
	       input = INVALID_HANDLE_VALUE;
	WfUpdateBundle bundle = {0};
	PROCESS_INFORMATION process;
	Active a = {0}, previous = {0}, retired = {0};
	uint64_t nonce;
	DWORD error;
	int rc = 3;
	bool started = false;
	if (wf_startup_state_path(L"LOCALAPPDATA", L"", &state, NULL, &error) !=
	                WF_OK ||
	        !(root = update_root(state, &pin))) {
		goto done;
	}
	for (unsigned i = 0; i < 40; i++) {
		lock = wf_update_instance_lock(state, true);
		if (lock != INVALID_HANDLE_VALUE) {
			break;
		}
		Sleep(125);
	}
	if (lock == INVALID_HANDLE_VALUE ||
	        !active_paths(root, anchor, slots) ||
	        BCryptGenRandom(NULL, (PUCHAR)&nonce, sizeof nonce,
	                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
		goto done;
	}
	names[0] = slots[0];
	names[1] = slots[1];
	if (last_active(names, &previous, &retired) && previous.tag[0] &&
	        (previous.tag[63] || !valid_tag(previous.tag) ||
	                !wf_update_newer(previous.tag, tag))) {
		goto done;
	}
	started = true;
	wf_update_checkpoint(L"before-prepare");
	write_result(root, anchor, WF_UPDATE_APPLY_INTERRUPTED);
	wf_update_checkpoint(L"after-prepare");
	memcpy(a.tag, tag, strlen(tag) + 1);
	swprintf(a.slot, WF_ARRAY_LEN(a.slot), L"image-%016llx",
	        (unsigned long long)nonce);
	input = verified_asset(root, a.tag, WF_VERSION, false, &zip);
	if (input == INVALID_HANDLE_VALUE || !staged_path(root, &a, &image) ||
	        !(installer ? stage_installer(root, anchor, tag, image)
	                    : wf_update_bundle_open(
	                              zip, image, true, &bundle)) ||
	        !wf_update_bundle_open(zip, image, false, &bundle) ||
	        wf_path_join(image, L"piero.exe", &exe) != WF_OK ||
	        !probe(exe, image, a.tag)) {
		goto done;
	}
	wf_update_checkpoint(L"before-activate");
	if (wf_slotfile_write(names, ACTIVE_MAGIC, NULL, NULL, &a, sizeof a,
	            sizeof a) != WF_OK) {
		goto done;
	}
	wf_update_checkpoint(L"after-activate");
	rc = 0;
	write_result(root, anchor, WF_UPDATE_APPLY_SELECTED);
	wf_update_checkpoint(L"after-result");
	if (retired.tag[0] && !retired.slot[22] &&
	        unreferenced_image(root, &retired) &&
	        cached_image(root, &previous, false)) {
		(void)cached_image(root, &retired, true);
	}
	CloseHandle(lock);
	lock = INVALID_HANDLE_VALUE;
	if (restart) {
		bool stopped;
		wf_update_checkpoint(L"before-restart");
		if (!restart_image(exe, image, anchor, &stopped)) {
			rc = 3;
		}
		wf_update_checkpoint(L"after-restart");
		if (rc && stopped &&
		        rollback(state, root, anchor, names, &a, &previous)) {
			wchar_t prior[32768], start[] = L"piero";
			if (module_path(prior) &&
			        launch(prior, start, NULL, NULL, &process,
			                CREATE_NEW_CONSOLE)) {
				CloseHandle(process.hThread);
				CloseHandle(process.hProcess);
			}
		}
	}
done:
	if (rc && started && lock != INVALID_HANDLE_VALUE) {
		write_result(root, anchor, WF_UPDATE_APPLY_FAILED);
	}
	wf_update_bundle_close(&bundle);
	if (input != INVALID_HANDLE_VALUE) {
		CloseHandle(input);
	}
	if (lock != INVALID_HANDLE_VALUE) {
		CloseHandle(lock);
	}
	if (pin != INVALID_HANDLE_VALUE) {
		CloseHandle(pin);
	}
	free(slots[0]);
	free(slots[1]);
	free(exe);
	free(image);
	free(zip);
	free(root);
	free(state);
	return rc;
}

bool wf_update_dispatch(int argc, wchar_t **argv, int *result)
{
#ifdef WF_UPDATE_TEST_CHECKPOINTS
	if (argc == 4 && !wcscmp(argv[1], L"--fixture-apply")) {
		char tag[64];
		*result = 3;
		if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[2],
		            -1, tag, sizeof tag, NULL, NULL) &&
		        valid_tag(tag) && wf_update_newer(WF_VERSION, tag)) {
			bool reinstall = !wcscmp(argv[3], L"installer-restart");
			*result = apply(tag,
			        reinstall || !wcscmp(argv[3], L"restart"),
			        reinstall || !wcscmp(argv[3], L"installer"));
		}
		return true;
	}
#endif
	if (argc == 3 && !wcscmp(argv[1], L"--piero-probe")) {
		*result = wcscmp(argv[2], L"v" WIDE(WF_VERSION)) ? 3 : 0;
		return true;
	}
	if (argc == 6 && !wcscmp(argv[1], L"--piero-apply")) {
		char tag[64];
		wchar_t *end;
		HANDLE parent =
		        (HANDLE)(uintptr_t)_wcstoui64(argv[2], &end, 16);
		*result = 3;
		if (!*end && parent && GetProcessId(parent) &&
		        GetProcessId(parent) != GetCurrentProcessId() &&
		        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		                argv[3], -1, tag, sizeof tag, NULL, NULL) &&
		        valid_tag(tag) && wf_update_newer(WF_VERSION, tag) &&
		        wf_update_has_keys() &&
		        (!wcscmp(argv[4], L"0") || !wcscmp(argv[4], L"1")) &&
		        (!wcscmp(argv[5], L"0") || !wcscmp(argv[5], L"1")) &&
		        WaitForSingleObject(parent, 120000) == WAIT_OBJECT_0) {
			*result = apply(
			        tag, argv[4][0] == L'1', argv[5][0] == L'1');
		}
		if (*result) {
			fputs("piero: update was not completed\n", stderr);
		}
		return true;
	}
	return false;
}

bool wf_update_forward(const wchar_t *state, const wchar_t *cwd, int *result)
{
	HANDLE pin;
	wchar_t *root = update_root(state, &pin), *paths[2] = {0}, anchor[64];
	WfSlotFile slots[2] = {0};
	bool ok = false;
	if (!root) {
		return false;
	}
	if (active_paths(root, anchor, paths)) {
		for (size_t i = 0; i < 2; i++) {
			wf_slotfile_read(paths[i], ACTIVE_MAGIC, sizeof(Active),
			        &slots[i]);
		}
		int first = wf_slotfile_pick(&slots[0], &slots[1]);
		Active selected = {0};
		if (first >= 0 && slots[first].body_n == sizeof selected) {
			memcpy(&selected, slots[first].body, sizeof selected);
		}
		for (int k = 0, i = first; k < 2 && i >= 0 && !ok;
		        k++, i = 1 - i) {
			Active a;
			if (!slots[i].whole || slots[i].body_n != sizeof a) {
				continue;
			}
			memcpy(&a, slots[i].body, sizeof a);
			if (!a.tag[0]) {
				break;
			}
			if (a.tag[63] || !valid_tag(a.tag) ||
			        !wf_update_newer(WF_VERSION, a.tag)) {
				continue;
			}
			/* Rollback can leave the rejected, newer version in the other slot. */
			if (k && !selected.tag[63] && valid_tag(selected.tag) &&
			        wf_update_newer(selected.tag, a.tag)) {
				continue;
			}
			wchar_t *zip = NULL, *image = NULL, *exe = NULL;
			wf_update_checkpoint(L"before-recover");
			HANDLE h = verified_asset(
			        root, a.tag, WF_VERSION, false, &zip);
			WfUpdateBundle bundle = {0};
			PROCESS_INFORMATION process;
			wchar_t *cmd = _wcsdup(GetCommandLineW());
			if (cmd && h != INVALID_HANDLE_VALUE &&
			        staged_path(root, &a, &image) &&
			        wf_update_bundle_open(
			                zip, image, false, &bundle) &&
			        wf_path_join(image, L"piero.exe", &exe) ==
			                WF_OK &&
			        SetEnvironmentVariableW(
			                L"PIERO_UPDATE_ANCHOR", anchor) &&
			        launch(exe, cmd, cwd, NULL, &process, 0)) {
				wf_update_bundle_close(&bundle);
				DWORD code;
				DWORD wait = WaitForSingleObject(
				        process.hProcess, 1000);
				if (wait == WAIT_TIMEOUT) {
					WaitForSingleObject(
					        process.hProcess, INFINITE);
				}
				if (GetExitCodeProcess(
				            process.hProcess, &code) &&
				        (wait == WAIT_TIMEOUT || code == 0)) {
					*result = (int)code;
					ok = true;
				}
				CloseHandle(process.hThread);
				CloseHandle(process.hProcess);
				wf_update_checkpoint(L"after-recover");
			}
			wf_update_bundle_close(&bundle);
			if (h != INVALID_HANDLE_VALUE) {
				CloseHandle(h);
			}
			free(cmd);
			free(exe);
			free(image);
			free(zip);
		}
	}
	for (size_t i = 0; i < 2; i++) {
		wf_slotfile_free(&slots[i]);
		free(paths[i]);
	}
	CloseHandle(pin);
	free(root);
	return ok;
}

#include "wf_update_win.h"
#include "wf_update_signature_win.h"
#include "wf_update_stage_win.h"
#include "wf_update_apply_win.h"
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include <sddl.h>
#include <stdio.h>

struct WfUpdateWorker
{
	volatile LONG refs, stop, progress;
	unsigned progress_start, progress_span;
	HANDLE done;
	bool manual;
	WfUpdateOperation operation;
	wchar_t *state;
	char current[64];
	char expected[64];
	WfUpdateResult result;
};
static void drop(WfUpdateWorker *w)
{
	if (InterlockedDecrement(&w->refs) == 0) {
		CloseHandle(w->done);
		free(w->state);
		free(w);
	}
}
static uint64_t seconds(void)
{
	FILETIME f;
	GetSystemTimeAsFileTime(&f);
	return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) /
	        10000000;
}
static bool claim(bool manual, WfUpdateState *state)
{
	/* The registry stores attempts, including offline/404 results. Failure to
	 * establish throttling refuses automatic I/O. No file journal is touched. */
	HANDLE token = NULL, mutex = NULL;
	union
	{
		TOKEN_USER alignment;
		BYTE bytes[1024];
	} user;
	DWORD n = sizeof user;
	LPWSTR sid = NULL;
	wchar_t name[256];
	HKEY key = NULL;
	bool ok = false;
	DWORD wait;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		return false;
	}
	if (!GetTokenInformation(token, TokenUser, &user, n, &n) ||
	        !ConvertSidToStringSidW(user.alignment.User.Sid, &sid)) {
		goto done;
	}
	if (swprintf(name, 256, L"Local\\piero.update.%ls", sid) < 0) {
		goto done;
	}
	mutex = CreateMutexW(NULL, FALSE, name);
	wait = mutex ? WaitForSingleObject(mutex, 0) : WAIT_FAILED;
	if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
		*state = WF_UPDATE_THROTTLED;
		goto done;
	}
	if (RegCreateKeyExW(HKEY_CURRENT_USER,
	            L"Software\\cyan-cs\\piero\\Updates", 0, NULL, 0,
	            KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &key,
	            NULL) == ERROR_SUCCESS) {
		uint64_t previous = 0, now = seconds();
		DWORD type = 0, bytes = sizeof previous;
		LSTATUS st = RegQueryValueExW(key, L"LastAttempt", NULL, &type,
		        (BYTE *)&previous, &bytes);
		bool valid = st == ERROR_FILE_NOT_FOUND ||
		        (st == ERROR_SUCCESS && type == REG_QWORD &&
		                bytes == sizeof previous);
		if (manual || wf_update_due(true, true, valid, now, previous)) {
			ok = RegSetValueExW(key, L"LastAttempt", 0, REG_QWORD,
			             (BYTE *)&now, sizeof now) == ERROR_SUCCESS;
		} else {
			*state = WF_UPDATE_THROTTLED;
		}
	}
	ReleaseMutex(mutex);
done:
	if (key) {
		RegCloseKey(key);
	}
	if (mutex) {
		CloseHandle(mutex);
	}
	if (sid) {
		LocalFree(sid);
	}
	if (token) {
		CloseHandle(token);
	}
	return ok;
}
static bool stopped(WfUpdateWorker *w, uint64_t deadline)
{
	return InterlockedCompareExchange(&w->stop, 0, 0) ||
	        GetTickCount64() >= deadline;
}

static bool supported_update_host(void)
{
	SYSTEM_INFO info;
	OSVERSIONINFOEXW required = {0};
	DWORDLONG mask = 0;
	GetNativeSystemInfo(&info);
	if (info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) {
		return false;
	}
	required.dwOSVersionInfoSize = sizeof required;
	required.dwMajorVersion = 10;
	required.dwBuildNumber = 22000;
	VER_SET_CONDITION(mask, VER_MAJORVERSION, VER_GREATER_EQUAL);
	VER_SET_CONDITION(mask, VER_BUILDNUMBER, VER_GREATER_EQUAL);
	return VerifyVersionInfoW(&required, VER_MAJORVERSION | VER_BUILDNUMBER,
	               mask) != 0;
}

static bool get(WfUpdateWorker *w,
        HINTERNET session,
        const wchar_t *host,
        const wchar_t *path,
        const wchar_t *headers,
        uint64_t deadline,
        void *body,
        HANDLE file,
        size_t cap,
        size_t *used,
        DWORD *status,
        wchar_t *redirect,
        DWORD redirect_bytes)
{
	HINTERNET connection = NULL, request = NULL;
	DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES |
	        WINHTTP_DISABLE_AUTHENTICATION;
	DWORD bytes = sizeof *status;
	char chunk[4096];
	bool ok = false;
	*used = 0;
	*status = 0;
	if (stopped(w, deadline)) {
		goto done;
	}
	connection =
	        WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
	if (!connection || stopped(w, deadline)) {
		goto done;
	}
	request = WinHttpOpenRequest(connection, L"GET", path, NULL,
	        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
	        WINHTTP_FLAG_SECURE);
	if (!request ||
	        !WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE,
	                &disable, sizeof disable)) {
		goto done;
	}
	if (stopped(w, deadline) ||
	        !WinHttpSendRequest(request, headers, (DWORD)-1L,
	                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
	        !WinHttpReceiveResponse(request, NULL)) {
		goto done;
	}
	if (!WinHttpQueryHeaders(request,
	            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
	            WINHTTP_HEADER_NAME_BY_INDEX, status, &bytes,
	            WINHTTP_NO_HEADER_INDEX)) {
		goto done;
	}
	if (*status != 200) {
		ok = true;
		if (*status == 302 && redirect) {
			ok = WinHttpQueryHeaders(request,
			             WINHTTP_QUERY_LOCATION,
			             WINHTTP_HEADER_NAME_BY_INDEX, redirect,
			             &redirect_bytes,
			             WINHTTP_NO_HEADER_INDEX) != 0;
		}
		goto done;
	}
	for (;;) {
		if (stopped(w, deadline)) {
			goto done;
		}
		DWORD got = 0,
		      want = cap - *used > 4096 ? 4096 : (DWORD)(cap - *used);
		void *target = file ? chunk : (char *)body + *used;
		if (!WinHttpReadData(request, target, want, &got)) {
			goto done;
		}
		*used += got;
		if (*used == cap) {
			goto done;
		}
		if (!got) {
			ok = !stopped(w, deadline);
			goto done;
		}
		if (file) {
			DWORD written;
			if (!WriteFile(file, chunk, got, &written, NULL) ||
			        written != got) {
				goto done;
			}
			InterlockedExchange(&w->progress,
			        (LONG)(w->progress_start +
			                (uint64_t)*used * w->progress_span /
			                        (cap - 1u)));
		}
	}
done:
	if (request) {
		WinHttpCloseHandle(request);
	}
	if (connection) {
		WinHttpCloseHandle(connection);
	}
	return ok;
}

static const wchar_t *release_redirect(const wchar_t *url)
{
	static const wchar_t prefix[] =
	        L"https://release-assets.githubusercontent.com";
	static const wchar_t asset_path[] =
	        L"/github-production-release-asset/";
	size_t n = sizeof prefix / sizeof *prefix - 1;
	size_t path_n = sizeof asset_path / sizeof *asset_path - 1;
	if (wcsncmp(url, prefix, n) || wcsncmp(url + n, asset_path, path_n) ||
	        !url[n + path_n] || url[n + path_n] == L'?') {
		return NULL;
	}
	for (const wchar_t *p = url + n + path_n; *p && *p != L'?'; p++) {
		if (!((*p >= L'0' && *p <= L'9') ||
		            (*p >= L'a' && *p <= L'z') ||
		            (*p >= L'A' && *p <= L'Z') || *p == L'-' ||
		            *p == L'/' || *p == L'_')) {
			return NULL;
		}
	}
	for (const wchar_t *p = url + n; *p; p++) {
		if (*p <= 32 || *p >= 127 || *p == L'\\' || *p == L'#') {
			return NULL;
		}
	}
	return url + n;
}

static bool get_release_asset(WfUpdateWorker *w,
        HINTERNET session,
        const char *tag,
        const char *name,
        uint64_t deadline,
        void *body,
        HANDLE file,
        size_t cap,
        size_t *used)
{
	wchar_t path[192], location[4096] = {0};
	DWORD status;
	const wchar_t *headers = L"Accept: application/octet-stream\r\n";
	if (swprintf(path, sizeof path / sizeof *path,
	            L"/cyan-cs/piero/releases/download/%hs/%hs", tag,
	            name) < 0 ||
	        !get(w, session, L"github.com", path, headers, deadline, body,
	                file, cap, used, &status, location, sizeof location)) {
		return false;
	}
	if (status == 302) {
		location[sizeof location / sizeof *location - 1] = 0;
		const wchar_t *target = release_redirect(location);
		if (!target ||
		        !get(w, session,
		                L"release-assets.githubusercontent.com", target,
		                headers, deadline, body, file, cap, used,
		                &status, NULL, 0)) {
			return false;
		}
	}
	return status == 200;
}

static bool cancelled(void *context)
{
	WfUpdateWorker *w = context;
	return InterlockedCompareExchange(&w->stop, 0, 0) != 0;
}

static bool download(WfUpdateWorker *w,
        HINTERNET session,
        const char *tag,
        const WfUpdateManifest *manifest,
        bool portable)
{
	const char *name = portable ? WF_UPDATE_PORTABLE : WF_UPDATE_INSTALLER;
	const WfUpdateAsset *asset =
	        portable ? &manifest->portable : &manifest->installer;
	WfUpdateStage stage;
	size_t used;
	w->progress_start = portable ? 0 : 50;
	w->progress_span = w->operation == WF_UPDATE_DOWNLOAD_PORTABLE ? 99
	        : portable                                             ? 50
	                                                               : 49;
	if (wf_update_cached(w->state, tag, name, asset, cancelled, w)) {
		return !cancelled(w);
	}
	if (cancelled(w) ||
	        !wf_update_stage_open(
	                &stage, w->state, tag, name, asset->size)) {
		return false;
	}
	bool ok = get_release_asset(w, session, tag, name,
	                  GetTickCount64() + 180000, NULL, stage.file,
	                  (size_t)asset->size + 1, &used) &&
	        used == asset->size &&
	        wf_update_stage_publish(&stage, asset, cancelled, w);
	wf_update_stage_close(&stage);
	return ok;
}

static WfUpdateResult fetch(WfUpdateWorker *w)
{
	WfUpdateResult r = {WF_UPDATE_UNAVAILABLE, {0}};
	HINTERNET session = NULL;
	char *body = NULL;
	size_t used;
	DWORD status;
	uint64_t deadline = GetTickCount64() + 15000;
	if ((w->operation == WF_UPDATE_CHECK && !claim(w->manual, &r.state)) ||
	        stopped(w, deadline)) {
		return r;
	}
	session = WinHttpOpen(L"piero update check",
	        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
	        WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session || !WinHttpSetTimeouts(session, 3000, 3000, 3000, 5000)) {
		goto done;
	}
	body = malloc(WF_UPDATE_BODY_MAX + 1);
	if (!body) {
		goto done;
	}
	if (!get(w, session, L"api.github.com",
	            L"/repos/cyan-cs/piero/releases/latest",
	            L"Accept: application/vnd.github+json\r\n", deadline, body,
	            NULL, WF_UPDATE_BODY_MAX + 1, &used, &status, NULL, 0)) {
		if (used > WF_UPDATE_BODY_MAX) {
			r.state = WF_UPDATE_INVALID;
		}
		goto done;
	}
	r = wf_update_response(w->current, status, body, used);
	if (r.state == WF_UPDATE_AVAILABLE &&
	        (w->manual || w->operation != WF_UPDATE_CHECK) &&
	        r.latest[0] == 'v' && wf_update_has_keys() &&
	        supported_update_host() &&
	        (w->operation == WF_UPDATE_CHECK ||
	                !strcmp(w->expected, r.latest))) {
		uint8_t signature[WF_UPDATE_SIGNATURE_SIZE + 1];
		size_t signature_size;
		WfUpdateManifest manifest;
		if (get_release_asset(w, session, r.latest, WF_UPDATE_MANIFEST,
		            deadline, body, NULL, WF_UPDATE_MANIFEST_MAX + 1,
		            &used) &&
		        get_release_asset(w, session, r.latest,
		                WF_UPDATE_SIGNATURE, deadline, signature, NULL,
		                sizeof signature, &signature_size) &&
		        wf_update_manifest_verify(body, used, signature,
		                signature_size, w->current, r.latest,
		                &manifest)) {
			r.state = WF_UPDATE_SIGNED_MANIFEST;
			if (w->operation != WF_UPDATE_CHECK &&
			        download(w, session, r.latest, &manifest,
			                true) &&
			        (w->operation != WF_UPDATE_DOWNLOAD_INSTALLER ||
			                download(w, session, r.latest,
			                        &manifest, false)) &&
			        wf_update_save_proof(w->state, r.latest, body,
			                used, signature)) {
				r.state = WF_UPDATE_DOWNLOADED;
			}
		}
	}
done:
	free(body);
	if (session) {
		WinHttpCloseHandle(session);
	}
	return r;
}
static DWORD WINAPI run(void *p)
{
	WfUpdateWorker *w = p;
	w->result = fetch(w);
	if (w->operation != WF_UPDATE_CHECK &&
	        w->result.state != WF_UPDATE_DOWNLOADED) {
		w->result.state = cancelled(w) ? WF_UPDATE_CANCELLED
		                               : WF_UPDATE_DOWNLOAD_FAILED;
	}
	SetEvent(w->done);
	drop(w);
	return 0;
}
static WfUpdateWorker *start(const char *current,
        bool manual,
        const wchar_t *state,
        const char *expected,
        WfUpdateOperation operation)
{
	if (!current || strlen(current) >= 64) {
		return NULL;
	}
	WfUpdateWorker *w = calloc(1, sizeof *w);
	if (!w) {
		return NULL;
	}
	w->refs = 2;
	w->manual = manual;
	w->operation = operation;
	if (state && !(w->state = _wcsdup(state))) {
		free(w);
		return NULL;
	}
	memcpy(w->current, current, strlen(current) + 1);
	if (expected) {
		memcpy(w->expected, expected, strlen(expected) + 1);
	}
	w->done = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (!w->done) {
		free(w->state);
		free(w);
		return NULL;
	}
	HANDLE thread = CreateThread(NULL, 0, run, w, 0, NULL);
	if (!thread) {
		w->refs = 1;
		drop(w);
		return NULL;
	}
	CloseHandle(thread);
	return w;
}

WfUpdateWorker *wf_update_start(const char *current, bool manual)
{
	return start(current, manual, NULL, NULL, WF_UPDATE_CHECK);
}

WfUpdateWorker *wf_update_download(const char *current,
        const wchar_t *state,
        const char *expected,
        WfUpdateOperation operation)
{
	if (!state || !expected || !wf_update_newer(current, expected) ||
	        !wf_update_has_keys() ||
	        (operation != WF_UPDATE_DOWNLOAD_PORTABLE &&
	                operation != WF_UPDATE_DOWNLOAD_INSTALLER)) {
		return NULL;
	}
	return start(current, true, state, expected, operation);
}

unsigned wf_update_progress(WfUpdateWorker *w)
{
	return (unsigned)InterlockedCompareExchange(&w->progress, 0, 0);
}

WfUpdateWorker *wf_update_auto_download(
        const char *current, const wchar_t *state, const char *expected)
{
	return state && expected && wf_update_has_keys() &&
	                wf_update_newer(current, expected)
	        ? start(current, false, state, expected,
	                  WF_UPDATE_DOWNLOAD_PORTABLE)
	        : NULL;
}
HANDLE wf_update_event(const WfUpdateWorker *w)
{
	return w->done;
}
bool wf_update_poll(WfUpdateWorker *w, WfUpdateResult *r, bool *manual)
{
	if (WaitForSingleObject(w->done, 0) != WAIT_OBJECT_0) {
		return false;
	}
	*r = w->result;
	*manual = w->manual;
	return true;
}
void wf_update_cancel(WfUpdateWorker *w)
{
	if (w) {
		InterlockedExchange(&w->stop, 1);
	}
}
void wf_update_disable_automatic(WfUpdateWorker *w)
{
	if (w && !w->manual) {
		wf_update_cancel(w);
	}
}
void wf_update_release(WfUpdateWorker *w)
{
	if (w) {
		wf_update_cancel(w);
		drop(w);
	}
}

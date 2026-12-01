#include "wf_test.h"
#include "wf_zipwriter.h"
#include "update/wf_update_bundle_win.h"
#include "update/wf_update_apply_win.h"
#include "path/cwd_neutralize.h"
#include "../tools/p0/p0_lab.h"

static bool pack(const wchar_t *path, const char *extra)
{
	ZipOut z = {0};
	uint8_t *data;
	size_t size;
	zip_add_s(&z, "piero.exe", "executable");
	zip_add_s(&z, "piero-path.exe", "helper");
	zip_add_s(&z, "LICENSE", "license");
	zip_add_s(&z, "languages/en.ini", "english");
	zip_add_s(&z, "languages/ja.ini", "japanese");
	zip_add_s(&z, "LICENSES/lib.txt", "license");
	if (extra) {
		zip_add_s(&z, extra, "junk");
	}
	zip_finish(&z, &data, &size);
	HANDLE h =
	        CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
	DWORD put;
	bool ok = h != INVALID_HANDLE_VALUE &&
	        WriteFile(h, data, (DWORD)size, &put, NULL) && put == size;
	if (h != INVALID_HANDLE_VALUE) {
		CloseHandle(h);
	}
	free(data);
	return ok;
}

int main(void)
{
	P0Lab lab = {0};
	wchar_t state[1024], zip[1024], image[1024], file[1024];
	WfUpdateBundle bundle;
	if (!p0_lab_open(&lab, "update-bundle", 1)) {
		return 1;
	}
	CHECK(p0_lab_path(&lab, L"state", state, 1024));
	HANDLE pin;
	DWORD error;
	CHECK(wf_private_directory_open(state, true, &pin, &error));
	if (pin != INVALID_HANDLE_VALUE) {
		CloseHandle(pin);
	}
	CHECK(p0_area_track(lab.area, L"state", 1));
	HANDLE shared = wf_update_instance_lock(state, false);
	CHECK(shared != INVALID_HANDLE_VALUE);
	HANDLE denied = wf_update_instance_lock(state, true);
	CHECK(denied == INVALID_HANDLE_VALUE);
	if (denied != INVALID_HANDLE_VALUE) {
		CloseHandle(denied);
	}
	if (shared != INVALID_HANDLE_VALUE) {
		CloseHandle(shared);
	}
	HANDLE exclusive = wf_update_instance_lock(state, true);
	CHECK(exclusive != INVALID_HANDLE_VALUE);
	if (exclusive != INVALID_HANDLE_VALUE) {
		CloseHandle(exclusive);
	}
	CHECK(p0_area_track(lab.area, L"state\\update-running.lock", 0));

	CHECK(p0_lab_path(&lab, L"ok.zip", zip, 1024));
	CHECK(pack(zip, NULL));
	CHECK(p0_area_track(lab.area, L"ok.zip", 0));
	CHECK(p0_lab_path(&lab, L"payload", image, 1024));
	CHECK(wf_update_bundle_open(zip, image, true, &bundle));
	CHECK(wf_update_bundle_open(zip, image, false, &bundle));
	CHECK(p0_lab_path(&lab, L"payload\\piero.exe", file, 1024));
	HANDLE swapped = CreateFileW(
	        file, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	CHECK(swapped == INVALID_HANDLE_VALUE);
	if (swapped != INVALID_HANDLE_VALUE) {
		CloseHandle(swapped);
	}
	wf_update_bundle_close(&bundle);
	CHECK(p0_area_track(lab.area, L"payload", 1));
	CHECK(p0_area_track(lab.area, L"payload\\languages", 1));
	CHECK(p0_area_track(lab.area, L"payload\\LICENSES", 1));
	CHECK(p0_area_track(lab.area, L"payload\\piero.exe", 0));
	CHECK(p0_area_track(lab.area, L"payload\\piero-path.exe", 0));
	CHECK(p0_area_track(lab.area, L"payload\\LICENSE", 0));
	CHECK(p0_area_track(lab.area, L"payload\\languages\\en.ini", 0));
	CHECK(p0_area_track(lab.area, L"payload\\languages\\ja.ini", 0));
	CHECK(p0_area_track(lab.area, L"payload\\LICENSES\\lib.txt", 0));
	CHECK(p0_lab_path(&lab, L"hostile.zip", zip, 1024));
	CHECK(pack(zip, "../outside.exe"));
	CHECK(p0_area_track(lab.area, L"hostile.zip", 0));
	CHECK(!wf_update_bundle_open(zip, image, false, &bundle));
	CHECK(p0_lab_path(&lab, L"outside.exe", file, 1024));
	CHECK(GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES);
	CHECK(p0_lab_close(&lab, 0 != wf_test_failures) == 0);
	return TEST_RESULT();
}

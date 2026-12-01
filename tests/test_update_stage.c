#include "wf_test.h"
#include "update/wf_update_stage_win.h"
#include "../tools/p0/p0_lab.h"

static bool cancel(void *ctx)
{
	(void)ctx;
	return true;
}

int main(void)
{
	P0Lab lab = {0};
	wchar_t root[1024], final[1024], matches[1100];
	WfUpdateStage stage;
	WfUpdateAsset asset = {3,
	        {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41,
	                0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61,
	                0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61,
	                0xf2, 0x00, 0x15, 0xad}};
	if (!p0_lab_open(&lab, "update-stage", 1)) {
		CHECK_FAIL("cannot create isolated update test directory");
		return TEST_RESULT();
	}
	CHECK(p0_lab_path(&lab, L"state", root, 1024));
	CHECK(p0_lab_path(&lab, L"state\\updates\\v2.1.0-piero-windows-x64.zip",
	        final, 1024));
	CHECK(swprintf(matches, 1100, L"%ls\\updates\\*.part", root) > 0);
	CHECK(!wf_update_stage_open(&stage, root, "v2.1.0", "..\\evil.exe", 3));
	CHECK(!wf_update_stage_open(&stage, root, "v2.1.0", WF_UPDATE_PORTABLE,
	        WF_UPDATE_ASSET_MAX + 1));
	for (unsigned i = 0; i < 6; i++) {
		if (!wf_update_stage_open(
		            &stage, root, "v2.1.0", WF_UPDATE_PORTABLE, 3)) {
			CHECK_FAIL("could not open private update stage");
			break;
		}
		if (i == 0) {
			CHECK(p0_area_track(lab.area, L"state", 1));
			CHECK(p0_area_track(lab.area, L"state\\updates", 1));
		}
		DWORD put;
		CHECK(WriteFile(stage.file, i == 1 ? "bad" : "abc",
		              i == 0 ? 2 : 3, &put, NULL) &&
		        put == (i == 0 ? 2u : 3u));
		CHECK(wf_update_stage_publish(&stage, &asset,
		              i == 2 ? cancel : NULL, NULL) == (i == 3));
		if (i == 5) {
			stage.created.FileId.Identifier[0] ^= 1;
		}
		wf_update_stage_close(&stage);
		if (i == 3) {
			CHECK(p0_area_track(lab.area,
			        L"state\\updates\\v2.1.0-piero-windows-x64.zip",
			        0));
		}
		CHECK((GetFileAttributesW(final) != INVALID_FILE_ATTRIBUTES) ==
		        (i >= 3));
		WIN32_FIND_DATAW found;
		HANDLE partial = FindFirstFileW(matches, &found);
		CHECK((partial != INVALID_HANDLE_VALUE) == (i == 5));
		if (partial != INVALID_HANDLE_VALUE) {
			wchar_t relative[320];
			CHECK(swprintf(relative,
			              sizeof relative / sizeof *relative,
			              L"state\\updates\\%ls",
			              found.cFileName) > 0);
			CHECK(p0_area_track(lab.area, relative, 0));
			FindClose(partial);
		}
	}
	if (wf_update_stage_open(
	            &stage, root, "v2.1.0", WF_UPDATE_INSTALLER, 3)) {
		DWORD put;
		CHECK(WriteFile(stage.file, "abc", 3, &put, NULL) && put == 3);
		CHECK(wf_update_stage_publish(&stage, &asset, NULL, NULL));
		wf_update_stage_close(&stage);
		CHECK(p0_area_track(lab.area,
		        L"state\\updates\\v2.1.0-piero-Setup-x64.exe", 0));
		CHECK(p0_lab_path(&lab,
		        L"state\\updates\\v2.1.0-piero-Setup-x64.exe", final,
		        1024));
		CHECK(GetFileAttributesW(final) != INVALID_FILE_ATTRIBUTES);
	} else {
		CHECK_FAIL("installer stage should be available");
	}
	CHECK(0 == p0_lab_close(&lab, 0 != wf_test_failures));
	return TEST_RESULT();
}

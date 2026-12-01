#include "wf_update_stage_win.h"
#include "wf_update_checkpoint.h"

#include <aclapi.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/wf_macro.h"
#include "fs/owned_delete.h"
#include "fs/wf_fileops_win.h"
#include "path/cwd_neutralize.h"
#include "path/wf_canonical_win.h"
#include "path/wf_path.h"
#include "xfer/wf_sha256_win.h"

bool wf_update_stage_open(WfUpdateStage *stage,
        const wchar_t *state,
        const char *tag,
        const char *name,
        uint32_t size)
{
	wchar_t *folder = NULL, *temporary = NULL;
	wchar_t final_leaf[112], partial_leaf[48];
	WfCanonicalPath canonical = {0};
	ULARGE_INTEGER available;
	HANDLE base = INVALID_HANDLE_VALUE;
	PSECURITY_DESCRIPTOR folder_sd = NULL;
	SECURITY_DESCRIPTOR file_sd;
	PSID owner = NULL;
	PACL dacl = NULL;
	SECURITY_ATTRIBUTES security = {sizeof security, &file_sd, FALSE};
	uint64_t nonce;
	DWORD error;
	bool ok = false;

	*stage = (WfUpdateStage){
	        .file = INVALID_HANDLE_VALUE, .folder = INVALID_HANDLE_VALUE};
	if (!state || !tag || tag[0] != 'v' ||
	        !wf_update_newer("0.0.0-0", tag) || !name ||
	        (strcmp(name, WF_UPDATE_PORTABLE) &&
	                strcmp(name, WF_UPDATE_INSTALLER)) ||
	        !size || size > WF_UPDATE_ASSET_MAX ||
	        !wf_private_directory_open(state, false, &base, &error) ||
	        wf_path_join(state, L"updates", &folder) != WF_OK ||
	        !wf_private_directory_open(
	                folder, false, &stage->folder, &error) ||
	        !wf_canonical_from_handle(stage->folder, &canonical, &error) ||
	        !GetDiskFreeSpaceExW(canonical.path, &available, NULL, NULL) ||
	        available.QuadPart < size ||
	        BCryptGenRandom(NULL, (PUCHAR)&nonce, sizeof nonce,
	                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 ||
	        swprintf(final_leaf, WF_ARRAY_LEN(final_leaf), L"%hs-%hs", tag,
	                name) < 0 ||
	        swprintf(partial_leaf, WF_ARRAY_LEN(partial_leaf),
	                L".%016llx.part", (unsigned long long)nonce) < 0 ||
	        wf_path_join(canonical.path, final_leaf, &stage->destination) !=
	                WF_OK ||
	        wf_path_join(canonical.path, partial_leaf, &temporary) !=
	                WF_OK ||
	        GetSecurityInfo(stage->folder, SE_FILE_OBJECT,
	                OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
	                &owner, NULL, &dacl, NULL,
	                &folder_sd) != ERROR_SUCCESS ||
	        !InitializeSecurityDescriptor(
	                &file_sd, SECURITY_DESCRIPTOR_REVISION) ||
	        !SetSecurityDescriptorOwner(&file_sd, owner, FALSE) ||
	        !SetSecurityDescriptorDacl(&file_sd, TRUE, dacl, FALSE) ||
	        !SetSecurityDescriptorControl(
	                &file_sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
		goto done;
	}
	stage->file = CreateFileW(temporary,
	        GENERIC_READ | GENERIC_WRITE | DELETE, 0, &security, CREATE_NEW,
	        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	ok = stage->file != INVALID_HANDLE_VALUE &&
	        GetFileInformationByHandleEx(stage->file, FileIdInfo,
	                &stage->created, sizeof stage->created);
	stage->created_known = ok;
done:
	if (folder_sd) {
		LocalFree(folder_sd);
	}
	if (base != INVALID_HANDLE_VALUE) {
		CloseHandle(base);
	}
	free(folder);
	free(temporary);
	wf_canonical_free(&canonical);
	if (!ok) {
		wf_update_stage_close(stage);
	}
	return ok;
}

bool wf_update_asset_matches(HANDLE file,
        const WfUpdateAsset *asset,
        bool (*cancel)(void *),
        void *ctx)
{
	LARGE_INTEGER size, zero = {0};
	uint8_t bytes[8192], digest[32];
	DWORD remaining = asset->size;
	FILE_ATTRIBUTE_TAG_INFO tag;
	FILE_STANDARD_INFO info;
	if ((cancel && cancel(ctx)) || GetFileType(file) != FILE_TYPE_DISK ||
	        !GetFileInformationByHandleEx(
	                file, FileAttributeTagInfo, &tag, sizeof tag) ||
	        (tag.FileAttributes &
	                (FILE_ATTRIBUTE_DIRECTORY |
	                        FILE_ATTRIBUTE_REPARSE_POINT)) ||
	        !GetFileInformationByHandleEx(
	                file, FileStandardInfo, &info, sizeof info) ||
	        info.NumberOfLinks != 1 || info.DeletePending ||
	        !GetFileSizeEx(file, &size) || size.QuadPart != asset->size ||
	        !SetFilePointerEx(file, zero, NULL, FILE_BEGIN)) {
		return false;
	}
	WfSha *hash = wf_sha_new();
	if (!hash) {
		return false;
	}
	while (remaining) {
		DWORD got,
		        want = remaining < sizeof bytes ? remaining
		                                        : sizeof bytes;
		if ((cancel && cancel(ctx)) ||
		        !ReadFile(file, bytes, want, &got, NULL) || !got ||
		        !wf_sha_update(hash, bytes, got)) {
			wf_sha_free(hash);
			return false;
		}
		remaining -= got;
	}
	return wf_sha_finish(hash, digest) &&
	        !memcmp(digest, asset->sha256, sizeof digest);
}

bool wf_update_stage_publish(WfUpdateStage *stage,
        const WfUpdateAsset *asset,
        bool (*cancel)(void *),
        void *ctx)
{
	DWORD error;
	wf_update_checkpoint(L"before-download-publish");
	if (!FlushFileBuffers(stage->file) ||
	        !wf_update_asset_matches(stage->file, asset, cancel, ctx) ||
	        (cancel && cancel(ctx)) ||
	        !wf_file_rename_noclobber(
	                stage->file, stage->destination, &error)) {
		return false;
	}
	wf_update_checkpoint(L"after-download-publish");
	CloseHandle(stage->file);
	stage->file = INVALID_HANDLE_VALUE;
	return true;
}

void wf_update_stage_close(WfUpdateStage *stage)
{
	if (stage->file != INVALID_HANDLE_VALUE) {
		if (stage->created_known) {
			(void)wf_owned_delete_update_file(
			        stage->file, &stage->created);
		}
		CloseHandle(stage->file);
	}
	if (stage->folder != INVALID_HANDLE_VALUE) {
		CloseHandle(stage->folder);
	}
	free(stage->destination);
	*stage = (WfUpdateStage){
	        .file = INVALID_HANDLE_VALUE, .folder = INVALID_HANDLE_VALUE};
}

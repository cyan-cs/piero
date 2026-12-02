#ifndef WF_UPDATE_APPLY_WIN_H
#define WF_UPDATE_APPLY_WIN_H

#include <windows.h>

#include "wf_update_manifest.h"

typedef enum
{
	WF_UPDATE_APPLY_NONE,
	WF_UPDATE_APPLY_INTERRUPTED,
	WF_UPDATE_APPLY_SELECTED,
	WF_UPDATE_APPLY_FAILED,
	WF_UPDATE_APPLY_ROLLED_BACK
} WfUpdateApplyResult;

bool wf_update_save_proof(const wchar_t *state,
        const char *tag,
        const void *data,
        size_t size,
        const uint8_t signature[64]);
bool wf_update_cached(const wchar_t *state,
        const char *tag,
        const char *asset,
        const WfUpdateAsset *expected,
        bool (*cancel)(void *),
        void *ctx);
HANDLE wf_update_instance_lock(const wchar_t *state, bool exclusive);
bool wf_update_schedule(const char *tag, bool restart, bool installer);
bool wf_update_is_installed(const wchar_t *state);
bool wf_update_dispatch(int argc, wchar_t **argv, int *result);
/* The restarted process takes ownership of this inherited event. */
HANDLE wf_update_restart_event(int argc, wchar_t **argv);
bool wf_update_forward(const wchar_t *state, const wchar_t *cwd, int *result);
WfUpdateApplyResult wf_update_apply_result(const wchar_t *state);

#endif

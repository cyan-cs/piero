#ifndef WF_UPDATE_STAGE_WIN_H
#define WF_UPDATE_STAGE_WIN_H

#include <windows.h>

#include "wf_update_manifest.h"

typedef struct
{
	HANDLE folder, file;
	wchar_t *destination;
	FILE_ID_INFO created;
	bool created_known;
} WfUpdateStage;

bool wf_update_stage_open(WfUpdateStage *stage,
        const wchar_t *state,
        const char *tag,
        const char *name,
        uint32_t size);
bool wf_update_stage_publish(WfUpdateStage *stage,
        const WfUpdateAsset *asset,
        bool (*cancel)(void *),
        void *ctx);
void wf_update_stage_close(WfUpdateStage *stage);
bool wf_update_asset_matches(HANDLE file,
        const WfUpdateAsset *asset,
        bool (*cancel)(void *),
        void *ctx);

#endif

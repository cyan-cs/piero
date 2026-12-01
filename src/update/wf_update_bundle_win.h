#ifndef WF_UPDATE_BUNDLE_WIN_H
#define WF_UPDATE_BUNDLE_WIN_H

#include <windows.h>
#include <stdbool.h>

/* This holds the complete validated image until process creation. */
typedef struct
{
	HANDLE pins[128];
	size_t count;
} WfUpdateBundle;

bool wf_update_bundle_open(const wchar_t *zip,
        const wchar_t *root,
        bool create,
        WfUpdateBundle *bundle);
void wf_update_bundle_close(WfUpdateBundle *bundle);
bool wf_update_bundle_prune(const wchar_t *zip, const wchar_t *root);

#endif

#ifndef WF_UPDATE_MANIFEST_H
#define WF_UPDATE_MANIFEST_H

#include "wf_update.h"

#define WF_UPDATE_MANIFEST_MAX 1024u
#define WF_UPDATE_SIGNATURE_SIZE 64u
#define WF_UPDATE_ASSET_MAX (128u * 1024u * 1024u)
#define WF_UPDATE_PORTABLE "piero-windows-x64.zip"
#define WF_UPDATE_INSTALLER "piero-Setup-x64.exe"
#define WF_UPDATE_MANIFEST "piero-update-v1.txt"
#define WF_UPDATE_SIGNATURE "piero-update-v1.sig"

typedef struct
{
	uint32_t size;
	uint8_t sha256[32];
} WfUpdateAsset;

typedef struct
{
	char commit[41];
	WfUpdateAsset portable, installer;
} WfUpdateManifest;

/* The caller must verify the signature over exactly these bytes. */
bool wf_update_manifest_parse(const void *bytes,
        size_t size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out);

#endif

#ifndef WF_UPDATE_SIGNATURE_WIN_H
#define WF_UPDATE_SIGNATURE_WIN_H

#include "wf_update_manifest.h"

bool wf_update_has_keys(void);
bool wf_update_manifest_verify(const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out);

#ifdef WF_UPDATE_TEST_PINS
bool wf_update_verify_fixture(const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out);
#endif

#endif

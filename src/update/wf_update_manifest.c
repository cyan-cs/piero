#include "wf_update_manifest.h"

#include <string.h>

static bool take(const char **p, const char *end, const char *s)
{
	size_t n = strlen(s);
	if (n > (size_t)(end - *p) || memcmp(*p, s, n)) {
		return false;
	}
	*p += n;
	return true;
}

static bool asset(
        const char **p, const char *end, const char *name, WfUpdateAsset *out)
{
	static const char hex[] = "0123456789abcdef";
	uint32_t size = 0;
	if (!take(p, end, name) || !take(p, end, "\t") || *p == end ||
	        **p < '1' || **p > '9') {
		return false;
	}
	while (*p < end && **p >= '0' && **p <= '9') {
		unsigned digit = (unsigned)(*(*p)++ - '0');
		if (size > (WF_UPDATE_ASSET_MAX - digit) / 10u) {
			return false;
		}
		size = size * 10u + digit;
	}
	if (!take(p, end, "\t") || end - *p < 64) {
		return false;
	}
	for (size_t i = 0; i < sizeof out->sha256; i++) {
		const char *a = strchr(hex, (*p)[i * 2]);
		const char *b = strchr(hex, (*p)[i * 2 + 1]);
		if (!a || !*a || !b || !*b) {
			return false;
		}
		out->sha256[i] = (uint8_t)((a - hex) * 16 + (b - hex));
	}
	*p += 64;
	out->size = size;
	return take(p, end, "\n");
}

bool wf_update_manifest_parse(const void *bytes,
        size_t size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out)
{
	WfUpdateManifest result = {0};
	if (!bytes || !out || !size || size > WF_UPDATE_MANIFEST_MAX || !tag ||
	        tag[0] != 'v' || !wf_update_newer(current, tag)) {
		return false;
	}
	const char *p = bytes, *end = p + size;
	if (!take(&p, end, "PIERO-UPDATE 1\n") || !take(&p, end, tag + 1) ||
	        !take(&p, end, "\nwindows\tx64\t22000\n") || end - p < 40) {
		return false;
	}
	for (size_t i = 0; i < 40; i++) {
		if (!p[i] || !strchr("0123456789abcdef", p[i])) {
			return false;
		}
	}
	memcpy(result.commit, p, 40);
	p += 40;
	if (!take(&p, end, "\n") ||
	        !asset(&p, end, WF_UPDATE_PORTABLE, &result.portable) ||
	        !asset(&p, end, WF_UPDATE_INSTALLER, &result.installer) ||
	        p != end) {
		return false;
	}
	*out = result;
	return true;
}

#include "wf_update_signature_win.h"

#include <windows.h>
#include <bcrypt.h>
#include <string.h>

#include "wf_update_keys.h"

static bool signature_ok(const char *key,
        const void *data,
        size_t size,
        const void *signature,
        size_t signature_size)
{
	struct
	{
		BCRYPT_ECCKEY_BLOB info;
		uint8_t coordinates[64];
	} blob = {{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, {0}};
	static const char hex[] = "0123456789abcdef";
	BCRYPT_KEY_HANDLE public_key = NULL;
	uint8_t digest[32];

	if (!data || !size || size > WF_UPDATE_MANIFEST_MAX || !signature ||
	        signature_size != WF_UPDATE_SIGNATURE_SIZE ||
	        strlen(key) != sizeof blob.coordinates * 2) {
		return false;
	}
	for (size_t i = 0; i < sizeof blob.coordinates; i++) {
		const char *a = strchr(hex, key[i * 2]);
		const char *b = strchr(hex, key[i * 2 + 1]);
		if (!a || !b) {
			return false;
		}
		blob.coordinates[i] = (uint8_t)((a - hex) * 16 + (b - hex));
	}
	if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0,
	            (PUCHAR)(uintptr_t)data, (ULONG)size, digest,
	            sizeof digest) < 0 ||
	        BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL,
	                BCRYPT_ECCPUBLIC_BLOB, &public_key, (PUCHAR)&blob,
	                sizeof blob, 0) < 0) {
		return false;
	}
	bool ok = BCryptVerifySignature(public_key, NULL, digest, sizeof digest,
	                  (PUCHAR)(uintptr_t)signature, (ULONG)signature_size,
	                  0) == 0;
	BCryptDestroyKey(public_key);
	return ok;
}

bool wf_update_has_keys(void)
{
	return update_keys[0] != NULL;
}

static bool manifest_verify(const char *const *keys,
        const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out)
{
	for (size_t i = 0; keys[i]; i++) {
		if (signature_ok(
		            keys[i], data, size, signature, signature_size)) {
			return wf_update_manifest_parse(
			        data, size, current, tag, out);
		}
	}
	return false;
}

#ifdef WF_UPDATE_TEST_PINS
bool wf_update_verify_fixture(const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out)
{
	char pin[129];
	const char *keys[] = {pin, NULL};
	return GetEnvironmentVariableA("PIERO_FIXTURE_PIN", pin, sizeof pin) ==
	        128 &&
	        manifest_verify(keys, data, size, signature, signature_size,
	                current, tag, out);
}
#endif

bool wf_update_manifest_verify(const void *data,
        size_t size,
        const void *signature,
        size_t signature_size,
        const char *current,
        const char *tag,
        WfUpdateManifest *out)
{
	return manifest_verify(update_keys, data, size, signature,
	        signature_size, current, tag, out);
}

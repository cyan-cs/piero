#include "wf_test.h"
#include "../src/update/wf_update_signature_win.c"

#define HEX32 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static const char manifest[] =
        "PIERO-UPDATE 1\n2.1.0\nwindows\tx64\t22000\n"
        "0123456789abcdef0123456789abcdef01234567\n" WF_UPDATE_PORTABLE
        "\t1048576\t" HEX32 "\n" WF_UPDATE_INSTALLER "\t2097152\t" HEX32 "\n";

static bool sign_fixture(const char *data,
        size_t size,
        char public_hex[129],
        uint8_t signed_bytes[64])
{
	BCRYPT_KEY_HANDLE key = NULL;
	if (BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &key, 256, 0) !=
	        0) {
		return false;
	}
	uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64], hash[32];
	ULONG actual = 0;
	static const char hex[] = "0123456789abcdef";
	if (BCryptFinalizeKeyPair(key, 0) != 0 ||
	        BCryptExportKey(key, NULL, BCRYPT_ECCPUBLIC_BLOB, blob,
	                sizeof blob, &actual, 0) != 0 ||
	        actual != sizeof blob ||
	        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0,
	                (PUCHAR)(uintptr_t)data, (ULONG)size, hash,
	                sizeof hash) != 0 ||
	        BCryptSignHash(key, NULL, hash, sizeof hash, signed_bytes, 64,
	                &actual, 0) != 0 ||
	        actual != 64) {
		BCryptDestroyKey(key);
		return false;
	}
	BCryptDestroyKey(key);
	for (size_t i = 0; i < 64; i++) {
		uint8_t value = blob[sizeof(BCRYPT_ECCKEY_BLOB) + i];
		public_hex[2 * i] = hex[value >> 4];
		public_hex[2 * i + 1] = hex[value & 15u];
	}
	public_hex[128] = 0;
	return true;
}

static bool read_fixture(
        const wchar_t *path, void *buf, size_t cap, size_t *size)
{
	FILE *f = NULL;
	if (_wfopen_s(&f, path, L"rb")) {
		return false;
	}
	*size = fread(buf, 1, cap, f);
	bool ok = !ferror(f) && feof(f);
	fclose(f);
	return ok;
}

int wmain(int argc, wchar_t **argv)
{
	if (argc == 4) {
		char data[WF_UPDATE_MANIFEST_MAX + 1], pin[129];
		uint8_t sig[WF_UPDATE_SIGNATURE_SIZE + 1];
		const char *pins[] = {pin, NULL};
		size_t n, sig_n;
		WfUpdateManifest out;
		return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		               argv[1], -1, pin, sizeof pin, NULL, NULL) &&
		                read_fixture(argv[2], data, sizeof data, &n) &&
		                read_fixture(
		                        argv[3], sig, sizeof sig, &sig_n) &&
		                manifest_verify(pins, data, n, sig, sig_n,
		                        "1.0.1", "v1.0.2", &out)
		        ? 0
		        : 1;
	}
	char data[sizeof manifest];
	const size_t version_at = sizeof "PIERO-UPDATE 1\n" - 1;
	size_t size = sizeof manifest - 1;
	memcpy(data, manifest, size);
	WfUpdateManifest out;
	CHECK(wf_update_manifest_parse(data, size, "2.0.0", "v2.1.0", &out));
	CHECK(out.portable.size == 1048576 && out.installer.size == 2097152);
	CHECK(!wf_update_manifest_parse(data, size, "2.1.0", "v2.1.0", &out));
	CHECK(!wf_update_manifest_parse(data, size, "2.2.0", "v2.1.0", &out));
	CHECK(!wf_update_manifest_parse(data, size, "2.0.0", "v2.1.1", &out));
	CHECK(!wf_update_manifest_parse(
	        data, size - 1, "2.0.0", "v2.1.0", &out));
	CHECK(!wf_update_manifest_parse(
	        data, size, "2.0.0", "v2.1.0-rc.1", &out));

	uint8_t signed_bytes[64], replacement_signature[64];
	char public_hex[129], replacement[129];
	if (!sign_fixture(data, size, public_hex, signed_bytes) ||
	        !sign_fixture(data, size, replacement, replacement_signature)) {
		CHECK_FAIL("could not sign the isolated test fixtures");
		return TEST_RESULT();
	}
	const char *both[] = {public_hex, replacement, NULL};
	const char *rotated[] = {replacement, NULL};
	CHECK(manifest_verify(both, data, size, signed_bytes,
	        sizeof signed_bytes, "2.0.0", "v2.1.0", &out));
	CHECK(manifest_verify(both, data, size, replacement_signature,
	        sizeof replacement_signature, "2.0.0", "v2.1.0", &out));
	CHECK(!manifest_verify(rotated, data, size, signed_bytes,
	        sizeof signed_bytes, "2.0.0", "v2.1.0", &out));
	CHECK(manifest_verify(rotated, data, size, replacement_signature,
	        sizeof replacement_signature, "2.0.0", "v2.1.0", &out));
	CHECK(!manifest_verify(rotated, data, size, replacement_signature,
	        sizeof replacement_signature, "2.2.0", "v2.1.0", &out));
	CHECK(signature_ok(
	        public_hex, data, size, signed_bytes, sizeof signed_bytes));
	CHECK(!wf_update_manifest_verify(data, size, signed_bytes,
	        sizeof signed_bytes, "2.0.0", "v2.1.0", &out));
	data[version_at] ^= 1;
	CHECK(!signature_ok(
	        public_hex, data, size, signed_bytes, sizeof signed_bytes));
	data[version_at] ^= 1;
	signed_bytes[0] ^= 1;
	CHECK(!signature_ok(
	        public_hex, data, size, signed_bytes, sizeof signed_bytes));
	return TEST_RESULT();
}

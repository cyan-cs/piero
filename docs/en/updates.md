[English](../en/updates.md) | [日本語](../ja/updates.md)

# Updates

After saving the initial setup for a new configuration, piero asks whether
stable-release checks may contact GitHub. With an existing configuration,
this choice is available in Settings > Updates.
The default is Not now. The choice is saved through the normal configuration
writer; automatic checking starts only after successful persistence. A missing,
malformed or future configuration never grants automatic network permission.

Settings > Updates offers automatic checks, Check now, the current version and
the latest result. Change the draft and save it with Ctrl+S. A manual check works
even when automatic checks are off. First-run choices and saved settings use the
same keys:

```ini
[updates]
enabled=false
consent_recorded=true
```

Checks run on a separate worker and do not wait on the UI thread. Automatic
attempts, including failures, are recorded under the user's registry state and
limited to once per 24 hours. Clock rollback or unreadable state defers automatic
checks; manual checks are explicit. No credentials, cookies or file contents are
sent. The version-check endpoint is
`https://api.github.com/repos/cyan-cs/piero/releases/latest`; redirects are refused.
Requests have connection/read timeouts and a 64 KiB response limit.

Only a strictly parsed newer stable semantic version is announced. Drafts,
prereleases, malformed/oversized replies and older versions are not offered.
Offline, private/no-release and rate-limit responses do not prevent startup.
Disabling checks prevents new automatic requests; an already in-flight request
is canceled between bounded operations. No background polling loop is used.

With a trusted release key built in, **Check now** also verifies the signature on
the manifest for a newer Windows 11 x64 release. Choose the portable ZIP or
Windows installer in Settings > Updates to approve that download. Piero checks the
release and signature again, reports progress and supports cancellation. It saves
the result as `<tag>-<asset-name>` under `updates` in the private local state folder
only after checking the exact byte count and reading back the SHA-256. An occupied
destination is kept. A process crash can leave an unpublished `.part` file.

The download uses HTTPS from the official release path. It can follow a single
redirect to the approved GitHub release asset origin. The product confirms the
signed manifest with Windows CNG and a pinned P-256 public key before fetching the
package. With no pinned key or no valid signature, only version information is
shown. The [release notes](https://github.com/cyan-cs/piero/releases) remain
available in a browser. Package selection is explicit.

To permit background ZIP downloads, enable **Allow automatic portable
downloads** and save the setting. The regular startup check must also be
enabled. An existing package is read back and hashed before it can satisfy a
download. The installer update downloads both the signed Setup executable
and the ZIP from the same release.

To use a downloaded update, select **Apply update and restart** or
**Apply update on exit**. The latter runs only after a normal exit,
and can be deferred. Open editor buffers and outstanding file operations prevent
application. A short-lived helper waits for the original process handle and
requires an exclusive lock before rechecking the signed ZIP. It extracts into
a new private directory and checks the complete package, including the version
reported by its executable. The activation record is separate from copy and
editor recovery journals. Startup checks the active directory against the ZIP
before launching it. A rejected activation falls back to the previous usable
record or the original executable. After activation, the updater removes files
from a displaced image only if no launch record references it, a fallback
image still verifies, and the displaced files match the signed ZIP. It keeps
archives, partial staging directories and images with unexpected files.
**Last update attempt** in **Settings → Updates** shows the most
recent application result, including a rollback or an interrupted attempt.

For an immediate restart, the new process acknowledges startup after its
first successful screen draw. If it exits before acknowledging or the
startup deadline expires, the updater stops the candidate before attempting
to restore the previous activation.

Both update formats use side-by-side activation. Keep the original executable as
the entry point. For an installer update, the AppId registration and the file
identity of its entry point must match. The helper checks the Setup executable
against the signed manifest and requires it to exit successfully after staging.
The staged installation must then match the signed ZIP file for file before it
can be activated. The original installation directory, PATH, and uninstall
registration are preserved. Uninstall removes the original entry point. The
update cache and user state are retained separately. The update helper does not
rewrite settings or recovery data. Transitions between versions must preserve
their ability to read user state after a rollback.

## Release signing

1. In an isolated signing environment, generate a named P-256 key. For example,
   use `openssl ecparam -name prime256v1 -genkey -noout -out release-private.pem`.
   Export the public key with `openssl pkey -in release-private.pem -pubout -outform DER -out release-public.der`.
2. Verify that the public DER is a P-256 SubjectPublicKeyInfo with an uncompressed
   point. Its hex prefix is `3059301306072a8648ce3d020106082a8648ce3d03010703420004`.
   Add the following 64 bytes, X then Y, as one lowercase hex line in
   `packaging/update-keys.txt`. Review and ship that public key in a client build.
3. Export the private key as PKCS#8 DER in the isolated signing environment
   (`openssl pkcs8 -topk8 -nocrypt -in release-private.pem -outform DER -out release-private.pk8`).
   Store its Base64 representation in the protected GitHub Actions secret
   `PIERO_UPDATE_SIGNING_KEY`. Keep private key material outside the repository
   and build artifacts.

Publication first checks the existing commit and package approval. With the
secret configured, the publisher signs the canonical manifest, verifies the
signature against a pinned key, and rechecks the two approved assets before
attaching both proof files. Without the secret, the release has only manual
assets. For rotation, ship clients with both public keys before switching the
signer. Remove the retired key from a subsequent vetted client. If a key is
compromised, stop using it and distribute a replacement client through an
independently verified channel. An already installed client that still pins the
compromised key cannot revoke it remotely.
Before retiring a key, replace any original entry point that only trusts that key
with a manually verified build that trusts its replacement.

# Releasing OpenMonitor

Releases are produced entirely by `.github/workflows/release.yml`: pushing a
`v*` tag builds ONE universal APK (arm64-v8a + armeabi-v7a + x86_64), signs
it with the release key, verifies the packaging invariants, and attaches the
APK + `checksums.txt` to a GitHub Release.

The single universal asset is deliberate (SPEC.md section 8): with exactly
one APK asset, Obtainium needs no APK picker and updates silently in the
background. Per-ABI APKs are not published.

## One-time setup: release signing key

The release keystore must be stable for the life of the app — Android only
allows in-place updates when the signing certificate matches, and
rotate/lose it means every user must uninstall and reinstall. Keep an
offline backup; it is never stored in the repository.

1. Generate the keystore (any machine with a JDK; keep the file private):

       keytool -genkeypair -v \
         -keystore openmonitor-release.keystore \
         -keyalg RSA -keysize 4096 -validity 10000 \
         -alias openmonitor

2. Base64-encode it and add three GitHub repository secrets
   (Settings → Secrets and variables → Actions):

   | Secret | Value |
   |---|---|
   | `RELEASE_KEYSTORE_BASE64` | `base64 -w0 openmonitor-release.keystore` |
   | `RELEASE_KEYSTORE_PASSWORD` | keystore password (same as key password) |
   | `RELEASE_KEYSTORE_ALIAS` | *(optional)* key alias; default `androiddebugkey` |

   The workflow decodes the base64 secret into a runner-temp keystore and
   passes it to `scripts/package_apk.sh` via `OM_KEYSTORE` /
   `OM_KEYSTORE_PASS` / `OM_KEYSTORE_ALIAS`. Debug builds keep using the
   local user-level debug keystore (`~/.android/debug-om.keystore`) and are
   never published.

   Note: debug- and release-signed builds cannot update each other in place
   (different certificates). Installing a release over a debug build (or
   vice versa) requires uninstalling first.

## Cutting a release

1. Bump the version in `app/AndroidManifest.xml` (`android:versionCode` +1,
   `android:versionName`) and the `project(... VERSION ...)` line in the
   root `CMakeLists.txt` — both together, in one commit.
2. Tag exactly `v<versionName>` (e.g. `v0.2.0`) and push the tag:

       git tag -a v0.2.0 -m "OpenMonitor v0.2.0"
       git push origin v0.2.0

   The workflow fails fast if the tag does not match the manifest
   `versionName` (SPEC.md section 8: tag == versionName).
3. The release job builds, signs (`--alignment-preserved true`), verifies
   (classes.dex stub present, zero permissions, `zipalign -c 16`, 16 KB
   `.so` page alignment, `apksigner verify`), then creates the GitHub
   Release with the universal APK + `checksums.txt`.

## Installing via Obtainium

Obtainium tracks GitHub releases natively:

1. Install Obtainium (F-Droid or GitHub: `ImranR98/Obtainium`).
2. Add app → paste the repository URL
   (`https://github.com/bin4ort/OpenMonitor`) → Obtainium lists the latest
   release's universal APK (`OpenMonitor-v<version>-universal.apk`) and
   auto-detects the package id `org.openmonitor`.
3. Install. Future releases with a higher `versionCode` update silently in
   the background — no picker, no reinstall prompt, because there is exactly
   one APK asset per release.

If the repository is private, Obtainium needs a personal access token
(Obtainium → app settings → "Add authentication header"; a fine-grained PAT
with read-only contents access on this repository suffices).
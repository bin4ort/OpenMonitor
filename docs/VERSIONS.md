# Pinned toolchain versions

Upgrades are deliberate, never automatic (SPEC.md section 3). The `android-build`
CI job downloads exactly these versions; bump them together with
`.github/workflows/ci.yml`.

## Android toolchain (toolchain workstream)

| Tool | Version | Pinned | Download |
|---|---|---|---|
| Android NDK | **r30** (revision `30.0.16248370`) | yes | https://dl.google.com/android/repository/android-ndk-r30-linux.zip |
| build-tools | **37.0.0** | yes | https://dl.google.com/android/repository/build-tools_r37_linux.zip |
| SDK platform (android.jar) | **android-37.2** (r02) | yes | https://dl.google.com/android/repository/platform-37.2_r02.zip |
| cmdline-tools | 24.0 (build 17093898) | no | https://dl.google.com/android/repository/commandlinetools-linux-17093898_latest.zip |
| platform-tools | 37.0.3 | no | via `sdkmanager "platform-tools"` |

### Notes

- **NDK r30** is the current stable release (r28+ emits 16 KB-page-aligned
  binaries by default — required for Android 15+ 16 KB-page devices; verified
  in CI with `llvm-objdump -p`: every `LOAD` segment shows `align 2**14`
  = `0x4000`). NDK r31 exists only as beta; do not use.
- **NDK r30 no longer ships `android.jar`** in its sysroot, so the
  `-I .../sysroot/usr/lib/android-36/android.jar` path from SPEC.md
  Appendix B does not exist for this NDK. `aapt2 link` therefore links
  against the SDK platform jar above (android-37.2 matches targetSdk 37).
  `scripts/package_apk.sh` auto-detects either location.
- **zipalign**: SPEC.md Appendix B writes `zipalign -p 16`; build-tools'
  zipalign fixes `-p` at 4 KB and offers `-P <4|16|64>` (mutually exclusive
  with `-p`) for the `.so` page size. The packaging script uses
  `zipalign -f -P 16 16`: `-P 16` for true 16 KB alignment of uncompressed
  `lib/<abi>/*.so` entries, base alignment 16 so stored `resources.arsc`
  and `classes.dex` are 16-byte aligned too (the final signed APK must pass
  `zipalign -c 16` — SPEC.md section 4.3 platform note).
- **apksigner alignment flag**: apksigner 0.9 (build-tools 37.0.0) defaults
  to `--alignment-preserved false`, which repacks uncompressed entries to
  4-byte alignment and breaks the zipalign above. `scripts/package_apk.sh`
  therefore signs with `--alignment-preserved true` and re-asserts
  `zipalign -c 16` + `zipalign -c -P 16 16` on the FINAL signed APK.
- **classes.dex stub**: Android 17 (API 37) PackageManager rejects APKs with
  no code path (SPEC.md section 4.3 platform note), so every APK carries a
  generated ~600 B `classes.dex` — one empty marker class, built with
  `javac` (JDK 17; Temurin in CI) + build-tools' `d8 --release --min-api 26`.
  The dex is a build artifact that never executes; all application logic
  remains 100% C++.
- **SDK platform**: there is no `platforms;android-37` package in the
  repository feed — the newest is **android-37.2** (r02), which matches
  targetSdk 37 and is what `aapt2 link` uses (both locally and in CI).
- **Debug keystore**: `scripts/package_apk.sh` creates
  `$HOME/.android/debug-om.keystore` (alias `androiddebugkey`) with
  `keytool -genkeypair` on first run — deliberately outside the repo.
  Override via `OM_KEYSTORE` / `OM_KEYSTORE_PASS` / `OM_KEYSTORE_ALIAS`.
  An explicitly set `OM_KEYSTORE` is never auto-created (release keys must
  be stable; see docs/RELEASING.md).
- User-level install layout on the build host (no root, no pacman): SDK root
  `$HOME/Android` with `cmdline-tools/latest`, `ndk/30.0.16248370`,
  `build-tools/37.0.0`, `platforms/android-37.2`, `platform-tools`.

## Vendored third-party (other workstreams)

| Tool | Version | Pinned | Notes |
|---|---|---|---|
| Dear ImGui | _TBD — UI workstream_ | | MIT, vendored under third_party/ |
| ImPlot | _TBD — UI workstream_ | | MIT, vendored under third_party/ |
| doctest | _TBD — core workstream_ | | MIT, vendored under third_party/ |
# OpenMonitor

Full-screen system monitor for Android (CPU / Memory / Network / Processes) —
`btop`-style, pure C++ (NDK, no Java/Kotlin sources), GPL-3.0-only, zero
runtime permissions. Package id `org.openmonitor` (minSdk 26 / Android 8.0,
targetSdk 37 / Android 17).

**Status:** v0.3.0 — real-data layer live (core-backed `CoreDataSource` over
the portable POSIX collectors: dedicated sampler thread, lock-free snapshot
publication, TSAN-clean). Tabs:

- **CPU** — total + per-core load, load averages, freq/temp (best-effort).
  A per-core sparkline grid redesign is in progress.
- **MEM** — RAM/swap (zram-aware), top-consumers table.
- **NET** — implemented; on Android 8+ an unprivileged app cannot read
  `/proc/net/*` (SELinux), so it degrades to `-` until the data-source
  decision lands (see issues).
- **PROC** — live process list with honest visibility scope: Android `hidepid`
  means an unprivileged app only sees processes of its own UID.
- **BATT** — battery state + consumption rate. On modern Android
  `/sys/class/power_supply` is SELinux-denied for apps, so this uses the
  documented JNI BatteryManager route; per-app battery usage is impossible
  unprivileged and is not shown.

## Install

Every release ships a signed **universal APK** (`OpenMonitor-v<version>-universal.apk`):
add this repository's URL to [Obtainium](https://github.com/ImranR98/Obtainium)
for direct install + automatic updates, or download the APK from Releases and
sideload it. Zero permissions, no trackers, no internet access by design.

## Architecture

- **UI**: vendored Dear ImGui + ImPlot (MIT) over EGL/GLES3 on a
  `NativeActivity` — no Java/Kotlin sources; input via `AInputQueue`.
- **Core**: portable POSIX collectors (`core/`) with injectable procfs roots
  (fixture-testable on host); `om::Sampler` + delta engines + 300-sample ring
  history; the app-layer data source publishes immutable snapshots via a
  lock-free handoff.
- **Packaging**: no Gradle — `aapt2` + `zipalign` + `apksigner` pipeline with
  a minimal `classes.dex` stub (Android 17 requires a code path), 16 KB page
  alignment on every ABI, stripped `.so` in shipped APKs.

## Build / test / QA

```sh
scripts/build_host.sh                 # host build + unit tests (doctest, headless ImGui)
scripts/build_android.sh arm64-v8a armeabi-v7a x86_64   # NDK cross-compile (env: NDK=...)
scripts/package_apk.sh --universal    # signed universal APK (set signing env per docs/RELEASING.md)
```

Test suite: ~131 cases / 114k+ assertions (collectors against recorded
fixtures, headless tab/widget tests). Device QA runs on headless emulators on
the VM server (see `docs/EMULATOR_ENV.md`): `scripts/qa_tabs.sh` (install +
launch + screenshot + crash scan) and `scripts/load_gen.sh` (run-as app-uid
load generation for the NET/PROC tabs). Visual QA loop: screencap + analysis
per iteration.

## Conventions (standing rules)

- GPL-3.0-only; SPDX header in every source file; dependencies MIT/BSD-only.
- **Python only for tests and permanent-asset generation** (user rule) —
  app code and general build tooling/scripts are C++/shell; Python scripts
  that generate committed assets (e.g., the icon-font pipeline) are allowed.
- Icons: custom SVG sources under `assets/icons/`, baked into an embedded
  icon font by `scripts/make_icon_font.py` (permanent-asset generation);
  never emoji or Unicode symbols as icons.
- Zero runtime permissions, asserted in CI.
- This README is updated at milestones; bugs and fixes are tracked as
  GitHub issues on this repository (closed with fix-commit references).

## License

GPL-3.0-only (see [LICENSE](LICENSE)). Vendored dependencies: Dear ImGui,
ImPlot (MIT, `third_party/`). Full spec, milestones, data-source table, and
open questions: [SPEC.md](SPEC.md).
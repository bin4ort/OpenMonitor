# AGENTS.md — operational guide for AI agents

Working context for AI agents on OpenMonitor. Humans: **README.md** is the
user-facing doc (keep it user-centric); **SPEC.md** is the design ground
truth. Update this file when workstreams, environment, or platform facts
change.

## Project snapshot

- OpenMonitor: full-screen Android system monitor (CPU / MEM / NET / PROC /
  BATT), btop-style. GPL-3.0-only, pure C++20 (NDK, zero Java/Kotlin
  sources), package id `org.openmonitor` (permanent after first release),
  minSdk 26 / targetSdk 37.
- State: v0.3.0 in development. Real-data layer live (`CoreDataSource` over
  `om::Sampler`: dedicated sampler thread, lock-free publication, TSAN
  clean), plus GPU/NPU foundation collectors (devfreq class + kgsl + Mali
  fallback scan, honest empty states; headless tab tests + probe script).
  Host suite ~187 cases / ~1.18M assertions. Universal APK ~18 MB
  (stripped, 3 ABIs).
- Device-verification status: MEM/PROC/BATT verified on emulator; CPU grid
  headless-only (platform denial, issue #8); NET degrades (issue #2).

## Standing rules (permanent user specs — never violate)

1. GPL-3.0-only; SPDX header in every source file
   (`// SPDX-License-Identifier: GPL-3.0-only` +
   `// SPDX-FileCopyrightText: 2026 OpenMonitor contributors`; `#` prefix
   for shell); dependencies MIT/BSD/public-domain only, vendored and pinned
   under `third_party/` with license texts.
2. Zero Java/Kotlin app sources. JNI escape hatch only after the pure-native
   path is *measured* insufficient (used: battery via BatteryManager;
   candidate: NET via TrafficStats — issue #2).
3. Zero runtime permissions, CI-asserted (no INTERNET or anything else).
4. Python only for tests and permanent-asset generation; everything else
   C++/shell.
5. Icons: custom SVG under `assets/icons/` (pipeline:
   `scripts/make_icon_font.py` bakes an icon font); never emoji/Unicode
   symbols as icons. Plain text labels and punctuation (· ° %) are fine.
6. Deanonymization: repo content/history must NEVER contain personal
   identifiers (no `/home/` paths, hostnames, IPs, usernames, emails).
   Commit identity `OpenMonitor contributors <openmonitor@localhost>` —
   set repo-local in every clone BEFORE the first commit (the global git
   config holds the user's personal email). Scan before push:
   `git grep -InE 'bin4ort|192\.168|10\.10\.|vmhost|KGPE|user|gmail|/mnt/nas|/srv/nas|/home/'`
7. Always commit work (path-scoped commits; never `git commit -a` in shared
   worktrees). Push without asking for approval.
8. Track bugs/fixes as GitHub issues on the repo; close with fix-commit
   reference + verification. Update README.md at milestones.

## Build / test / QA

- Host: `scripts/build_host.sh` (doctest + headless ImGui, `OM_BUILD_UI=ON`).
  Run the suite as `mkdir -p .tmptest && TMPDIR=$PWD/.tmptest
  build/host/tests/om_tests` — tests write fixtures under TMPDIR and fail
  (case-level, no assertion failures) if it is missing.
- Android: `NDK=/home/user/Android/ndk/30.0.16248370`;
  `scripts/build_android.sh arm64-v8a armeabi-v7a x86_64`;
  `scripts/package_apk.sh --universal` (dex stub for Android 17, 16 KB
  alignment, `apksigner --alignment-preserved true`, llvm-strip). Signing:
  `docs/RELEASING.md`. Release checklist: issue #19 (strip diagnostic
  instrumentation before the first tag).
- Device QA: headless emulators on vmhost — `docs/EMULATOR_ENV.md` (AVD1/
  AVD2 + coreqa fleet, tunnels 15555–15560, `vm` script, `scripts/
  load_gen.sh` run-as load, `scripts/qa_tabs.sh`, `scripts/
  probe_gpu_npu.sh` for GPU/NPU capability dumps). Visual QA loop:
  `adb exec-out screencap -p` + analysis per iteration.

## Environment map

- AI box (this host): repo checkout `/mnt/nas/Agent/OpenMonitor` (NAS);
  NDK r30 + build-tools 37 under `~/Android`; adb tunnels into vmhost.
- vmhost (VM server, [hardware], 32C/124G, KVM): emulator host; AVD disks
  `/mnt/nas/VMs/<name>` (== `/mnt/nas/VMs/<name>` on the AI box —
  create from the AI box via NFS, never on the NAS itself); `~/.scripts/vm`
  (+ `vm-om2`, `coreqa` subcommand); `~/root-setup.sh` hand-off for
  zero-prompt sudo (user runs it).
- Repo layout: `core/` (portable POSIX collectors, injectable roots),
  `ui/` (ImGui tabs + widgets), `app/` (NativeActivity shell, data source,
  JNI helpers), `tests/` (fixtures + doctest), `scripts/`, `docs/`,
  `third_party/` (imgui/implot, MIT).
- CMake globs sources (`GLOB_RECURSE CONFIGURE_DEPENDS`) — new `.cpp` files
  build automatically; never edit CMakeLists to add files.

## Platform facts (hard-won — verify, don't assume)

- SELinux (Enforcing) app-context access map, API 37 emulator:
  DENIED — `/proc/stat` (**dontaudit-suppressed: no avc log ever appears**),
  `/proc/loadavg`, `/proc/swaps`, `/proc/vmstat`, `/proc/uptime`,
  `/proc/pressure/*`, `/proc/net/*`, `/sys/class/thermal`,
  `/sys/class/power_supply`. READABLE — `/proc/meminfo`, same-uid
  `/proc/<pid>/*`, sysfs cpufreq, `/sys/devices/system/cpu/online`.
  Retail devices may differ — probe per device (issue #8 options pending).
- JNI: `JNI_OnLoad` is NOT called for NativeActivity libs; dlopen of
  libjavacore is blocked by the linker namespace; sanctioned VM route =
  `ANativeActivity::vm` (see `app/jni_battery.cpp`).
- `hidepid=2`: an unprivileged app sees only own-UID processes (PROC-tab
  honesty). The run-as context KEEPS gid 3009 — never use run-as to judge
  the app's own pid view.
- Emulator glue hard-caps x86/x86_64 AVDs at 6 cores (arm64 exempt);
  `adb emu` commands do NOT work over ssh tunnels (run them on vmhost).
- Android 17 (API 37) rejects native-only APKs (dex stub required);
  apksigner ≥ 0.9 defaults break zipalign (use `--alignment-preserved
  true`, base 16; order: zip → zipalign → sign → verify).
- NFS builds are slow and produce `.nfs*` artifacts — clone to local disk.

## Workstreams & conventions

- Parallel subagent work: disjoint file ownership per child, frozen
  contracts in dispatch contexts, neutral identity, path-scoped commits;
  the parent merges and verifies everything (see `parallel-delegation`
  skill; `android-native-cpp` + `android-vm-qa-env` skills for the
  Android/VM specifics).
- Open decisions (issue refs): #2 NET source (TrafficStats recommended);
  #8 CPU source options (accept degradation / retail probe / core count via
  `cpu/online`); #13 fake network state; #14 settings menu; #15 7-day
  history; #17 graph burst-QA; #18 PROC kill; ARM phone/tablet emulation +
  session access (in flight).
- AVD2 currently runs the diagnostic build (issue #8); AVD1 = clean QA.
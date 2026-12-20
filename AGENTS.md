# AGENTS.md — operational guide for AI agents

Working context for AI agents on OpenMonitor. Humans: **README.md** is the
user-facing doc (keep it user-centric); **SPEC.md** is the design ground
truth. Environment-specific details (hosts, mounts, toolchain paths, emulator
fleet, worker-pool dirs) live in **AGENTS.local.md** — a git-ignored file in
the main checkout (user decision 2026-12-20: keep this file publish-safe).
Fresh clones do not contain AGENTS.local.md; read it from the main checkout
when you need environment details. Update this file when workstreams or
platform facts change; update AGENTS.local.md when the environment changes.

## Project snapshot

- OpenMonitor: full-screen Android system monitor (CPU / MEM / NET / PROC /
  BATT), btop-style. GPL-3.0-only, pure C++20 (NDK, zero Java/Kotlin
  sources), package id `org.openmonitor` (permanent after first release),
  minSdk 26 / targetSdk 37.
- State: v0.3.0 in development. Real-data layer live (`CoreDataSource` over
  `om::Sampler`: dedicated sampler thread, lock-free publication, TSAN
  clean). Landed since: CPU frequency meter (per-core + cluster, issue
  #20), GPU/NPU foundation collectors (best-effort devfreq/kgsl/Mali scan,
  honest empty states, issue #22), notification rules engine + JNI delivery
  foundation (issue #21; rules ship disabled). Host suite 217 cases /
  ~1.32M assertions. Universal APK ~18 MB (stripped, 3 ABIs).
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
3. Zero sensitive runtime permissions, CI-asserted. The single permitted
   exception: `POST_NOTIFICATIONS` (notifications, 2026-12-20); no other
   permissions, ever.
4. Python only for tests and permanent-asset generation; everything else
   C++/shell.
5. Icons: custom SVG under `assets/icons/` (pipeline:
   `scripts/make_icon_font.py` bakes an icon font); never emoji/Unicode
   symbols as icons. Plain text labels and punctuation (· ° %) are fine.
6. Deanonymization: repo content/history must NEVER contain personal
   identifiers (no home-directory paths, hostnames, IPs, usernames, emails).
   Commit identity `OpenMonitor contributors <openmonitor@localhost>` —
   set repo-local in every clone BEFORE the first commit (the global git
   config holds the user's personal email). Run the identifier scan
   documented in AGENTS.local.md before every push.
7. Always commit work (path-scoped commits; never `git commit -a` in shared
   worktrees). Push without asking for approval.
8. Track bugs/fixes as GitHub issues on the repo; close with fix-commit
   reference + verification. Update README.md at milestones.

## Build / test / QA

- Host: `scripts/build_host.sh` (doctest + headless ImGui, `OM_BUILD_UI=ON`).
- Android: NDK r30 (exact path in AGENTS.local.md);
  `scripts/build_android.sh arm64-v8a armeabi-v7a x86_64`;
  `scripts/package_apk.sh --universal` (dex stub for Android 17, 16 KB
  alignment, `apksigner --alignment-preserved true`, llvm-strip). Signing:
  `docs/RELEASING.md`. Release checklist: issue #19 (strip diagnostic
  instrumentation before the first tag).
- Device QA: headless emulator fleet — `docs/EMULATOR_ENV.md` +
  AGENTS.local.md (fleet names, tunnels, session tooling
  `scripts/emulator_session.sh`, load generation `scripts/load_gen.sh`,
  `scripts/qa_tabs.sh`). Visual QA loop: `adb exec-out screencap -p` +
  vision analysis per iteration.

## Platform facts (hard-won — verify, don't assume)

- SELinux (Enforcing) app-context access map, API 37 emulator:
  DENIED — `/proc/stat` (**dontaudit-suppressed: no avc log ever appears**),
  `/proc/loadavg`, `/proc/swaps`, `/proc/vmstat`, `/proc/uptime`,
  `/proc/pressure/*`, `/proc/net/*`, `/sys/class/thermal`,
  `/sys/class/power_supply`. READABLE — `/proc/meminfo`, same-UID
  `/proc/<pid>/*` **within the same SELinux domain** (run-as victims live in
  `u:r:runas_app:s0` — same UID is NOT enough under Enforcing; the scanner
  silently skips them, dontaudit-suppressed), sysfs cpufreq,
  `/sys/devices/system/cpu/online`.
  Retail devices may differ — probe per device (issue #8 options pending).
- JNI: `JNI_OnLoad` is NOT called for NativeActivity libs; dlopen of
  libjavacore is blocked by the linker namespace; sanctioned VM route =
  `ANativeActivity::vm` (see `app/jni_battery.cpp`).
- `hidepid=2`: an unprivileged app sees only own-UID processes (PROC-tab
  honesty). The run-as context KEEPS gid 3009 — never use run-as to judge
  the app's own pid view.
- Emulator glue hard-caps x86/x86_64 AVDs at 6 cores. ARM64 guests are
  IMPOSSIBLE on x86_64 hosts (emulator launcher architecture gate, verified
  across stable/canary/preview lineages — 2026-12-20). `adb emu` commands
  do NOT work over ssh tunnels (run them on the VM server itself).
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
- DSH harness agents are additional parallel workers (user directive
  2026-12-20; `deepseek-harness` skill): isolated worker clones, prompt
  files, and NDJSON logs in the dirs documented in AGENTS.local.md; same
  merge-verification gate (identity, scope, leak scan, suite re-run)
  before merging.
- Open decisions (issue refs): #2 NET source (TrafficStats recommended);
  #8 CPU source options (accept degradation / retail probe / core count via
  `cpu/online`).
- In flight via DSH workers (2026-12-20): #13 fake network state; #14
  settings menu; #15 7-day history; #17 graph burst-QA; #18 PROC kill;
  #20 CPU frequency meter; #21 notifications; #22 GPU/NPU foundation.
- Resolved 2026-12-20 (user): ARM64 guest emulation on the x86_64 VM is
  impossible → the x86 fleet serves functional QA; arm64 stays verified at
  artifact level; physical devices remain the runtime gate per milestone.
  Session access for the x86 fleet is delivered via
  `scripts/emulator_session.sh`.
- AVD2 currently runs the diagnostic build (issue #8); AVD1 = clean QA.
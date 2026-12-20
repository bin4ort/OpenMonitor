# OpenMonitor — Project Specification

| | |
|---|---|
| **Status** | Draft v0.1 (2026-12-18) — awaiting review |
| **License** | GPL-3.0-only (SPDX: `GPL-3.0-only`) |
| **Working dir** | internal — not recorded in this repo |
| **Upstream** | GitHub repo, created in M0 (see §8: visibility + commit hygiene) |

---

## 1. Vision

OpenMonitor is a full-screen system monitor for Android — the spiritual successor
of `top`/`htop`/`btop` in graphical form. It closes the gap left by simple CPU
stat widgets (e.g. *CPU Stats* on F-Droid) by adding Memory, Network and Process
views in the same app.

Design language: dense, dark, graph-forward, monospace-ish numerics — a `btop`
feel rendered natively on Android. Touch-first, but also usable with mouse/trackpad.

**Hard principles (non-negotiable):**

1. **C++ only.** Zero Java/Kotlin *application* sources. Build tooling (CMake,
   clang, aapt2, apksigner) is tooling, not app code — that is acceptable.
2. **GPL-3.0-only.** No "or later". Every source file carries an SPDX header.
3. **Zero sensitive runtime permissions.** No `INTERNET`, no storage,
   nothing — the app physically cannot phone home; a feature and an F-Droid
   selling point. Single user-grantable exception (2026-12-20, user request):
   `POST_NOTIFICATIONS` for alert delivery (API 33+; below that no permission
   is needed). Notifications are off until the user grants it; everything
   else works without it.
4. **No root required.** Everything works on a stock, unmodified device.
5. **Core is portable POSIX C++.** The stats engine has no Android dependencies,
   so it is unit-testable on the VM server and in CI, and the Android layer is a
   thin shell.

## 2. Scope

### In scope (v1.0)

- **CPU tab** — per-core + total utilization, frequencies, governor, load, temps
- **Memory tab** — RAM/swap/zram breakdown, history, top consumers (visible scope)
- **Network tab** — per-interface rates and totals, errors/drops, history
- **Process tab** — process list of everything the OS lets an unprivileged app
  see (see §7.4 for the Android `hidepid` constraint — handled honestly in UI)
- Settings overlay: refresh interval, loopback visibility, theme accent,
  screenshot capture, log folder, notification thresholds
- About screen: version, license text pointer, source URL

Added 2026-12-20 (user request, landing in 0.4.x):

- **CPU frequency meter** — per-core current frequency (MHz) in the CPU tab
  plus cluster min/max and governor where exposed; honest `-` where the
  kernel exposes nothing.
- **Notifications** — threshold alerts: CPU load, memory usage, temperature,
  battery events. Pure-C++ rules engine (edge-triggered, cooldowns) + in-app
  alert list + system delivery via pure JNI (§6, §7).
- **GPU/NPU tab foundation** — scaffolding only: best-effort sysfs scan
  (`/sys/class/devfreq/*`, vendor kgsl/Mali paths), honest empty states,
  capability probe. Full GPU/NPU metrics remain long-term (table below).

### Explicitly out of scope (v1)

| Item | Why / future note |
|---|---|
| **GPU tab — full metrics** | Foundation shipped 2026-12-20 (best-effort scan + honest empty states); full per-engine/per-process metrics remain long-term. No standardized Android API exists; vendor sysfs (`/sys/class/kgsl/...` Adreno, Mali `devfreq` nodes) is OEM-specific and per-process GPU memory is often root-only. |
| **NPU tab — real metrics** | Foundation only (devfreq scan + honest empty state). No public kernel interface on any mainstream SoC; vendor SDKs (e.g. Qualcomm QNN/HTP) are proprietary/NDA-gated. Research note only. |
| ~~Battery/charging tab~~ | Shipped as the BATT tab (v0.2.0, `/sys/class/power_supply`). Per-app battery history remains out of scope (unavailable to unprivileged apps). |
| Per-app network usage | Requires root or Shizuku-style bridge; interface-level only in v1. |
| Process kill (root-level) | Same-uid kill via `kill()` ships as a PROC action (2026-12-20); killing other-uid/system processes stays out of scope (invisible anyway, §7.4). |
| Home-screen widget / status-bar overlay | Different architecture (Java widgets or accessibility); revisit post-v1. |
| iOS / desktop | Android only. |
| i18n beyond English | String table structured for it; English only for v1. |

## 3. Platform targets

| | |
|---|---|
| minSdk | 26 (Android 8.0) — covers the `hidepid` behavior baseline |
| targetSdk | 37 (Android 17, stable since June 2026 — user's main device runs it; F-Droid has no target requirement) |
| ABIs | `arm64-v8a` (devices), `x86_64` (emulator). `armeabi-v7a` optional — the universal release APK (§8) makes including it nearly free (size cost only) |
| Toolchain | Android NDK, **pinned ≥ r28** (r28+ emits 16 KB-page-aligned binaries by default — required for Android 15+ 16 KB-page devices; verify with `llvm-objdump -p` in CI) |
| C++ standard | C++20 |
| Build system | CMake (host + Android via toolchain file) |

Pinned NDK version recorded in `docs/VERSIONS.md` and CI. Upgrades are deliberate,
never automatic.

## 4. Tech stack decisions (with rationale)

### 4.1 App shell: `android.app.NativeActivity`, pure NDK

The APK's manifest declares the **framework-provided** `android.app.NativeActivity`
as the launcher activity and points `android.app.lib_name` at our shared library.
We write **no Java/Kotlin at all** — lifecycle, touch input (`AInputQueue`), and
the window come to us as C APIs. This is the standard pure-NDK pattern and keeps
"C++ only" literally true.

- Entry point: `ANativeActivity_onCreate` (NDK C API).
- Input: Android backend of ImGui (`ImGui_ImplAndroid_*`) fed from `AInputQueue`.
- Lifecycle: pause the sampler thread in `onPause`, resume in `onResume`
  (battery hygiene; no foreground service needed).
- If a future feature truly needs a Java-only API (e.g. `filesDir` path), the
  allowed escape hatch is **C-side JNI calls only** (still no Java sources),
  and only after a pure-native workaround is documented as insufficient.
  v1 needs no such thing (settings persistence is deferred; if added, the app
  data dir is derivable from `/proc/self/cmdline`, which on Android is the
  package name).

### 4.2 Rendering: EGL + OpenGL ES 3.0 + Dear ImGui + ImPlot

- **Dear ImGui** (MIT) + **ImPlot** (MIT) for immediate-mode UI and graphs.
  Both are C++, MIT-licensed → compatible with distribution under GPL-3.0-only.
- ImGui ships a proven Android example (`examples/example_android_opengl3`:
  NativeActivity + EGL + GLES3 + Android input backend). We vendor ImGui/ImPlot
  as a pinned snapshot under `third_party/` (no package manager, reproducible).
- The rendering layer is abstracted behind a thin interface so a fully custom
  widget set could replace ImGui later without touching `core/`.
- Font: load the system Roboto TTF at runtime (world-readable on AOSP and
  present on effectively all devices); build-time fallback: a small permissive
  font embedded as a generated C array.

### 4.3 Packaging: CMake + aapt2 script pipeline (no Gradle)

A pure-native APK needs no dex step (no Java bytecode). The pipeline is fully
scriptable and CI-friendly:

1. CMake builds `libopenmonitor.so` per ABI (NDK toolchain file).
2. `aapt2 compile` + `aapt2 link` produce the base APK (manifest + resources).
3. `.so` files are zipped into `lib/<abi>/`.
4. `zipalign -p 16` (16 KB page alignment) + `apksigner` (debug keystore for
   dev; release keystore is user-managed, never in the repo).

**Fallback:** if the script pipeline hits an unexpected tooling wall, a minimal
Gradle project used *only* as a CMake wrapper is permitted — but it must remain
free of app-level Java/Kotlin code, and the decision must be recorded in this
spec. Default: script pipeline.

**Platform note (verified 2026-12-19 on an API 37.2 emulator):** Android 17's
PackageManager rejects APKs with no code path —
`INSTALL_FAILED_INVALID_APK: ... code is missing` — even when valid native
libraries are present. The pipeline therefore generates a minimal
`classes.dex` stub (one empty marker class via javac+d8, a few hundred bytes;
a build artifact that never executes — all application logic remains 100%
C++). Verified: the identical APK without the stub fails to install; with it,
it installs and launches. CI asserts the stub's presence and
`zipalign -c 16` on the final signed APK (signing tools can shift the stored
`resources.arsc`; alignment must hold after signing).

### 4.4 Data: `core/` — portable POSIX collectors

All statistics come from `/proc` and `/sys` (see §7). The core library:

- takes a **procfs root path** as a parameter (default `/proc`) → unit tests
  point it at recorded fixtures, and the same code runs natively on the VM
  server for development without a device;
- has **zero Android includes**;
- never crashes on missing/unreadable nodes — missing data degrades to
  "metric unavailable" in the UI (OEM kernels vary; see §9).

## 5. Architecture

```
┌─────────────────────────────────────────────────────────┐
│ ui/          ImGui screens: tabs, graphs, lists, theme  │
├─────────────────────────────────────────────────────────┤
│ app/         Android shell: NativeActivity lifecycle,   │
│              EGL/GLES3 context, AInputQueue → ImGui,    │
│              sampler thread orchestration               │
├─────────────────────────────────────────────────────────┤
│ core/        Portable C++20 collectors (POSIX only):    │
│              cpu/ mem/ net/ proc/ thermal/  + snapshot  │
│              ring buffers, delta math, config           │
└─────────────────────────────────────────────────────────┘
```

### Threading model

- **Main thread:** EGL/GL context + ImGui render loop (redraw on tick and on
  input; no busy-wait).
- **Sampler thread:** one `tick` per refresh interval (default 1000 ms;
  selectable 0.5/1/2/5 s). Reads `/proc`, computes deltas against the previous
  sample, publishes an **immutable snapshot** (atomically swapped pointer /
  seqlock — readers never block, never see torn state).
- **Process scanner thread:** separate, slower cadence (~3 s), incremental walk
  of `/proc/<pid>` with a persistent pid table (name/uid cached across scans so
  per-process CPU% is a delta between scans).
- Ring buffers: 300 samples history (5 min at 1 s), fixed capacity, no
  allocation in the hot path.

### Repo layout

```
OpenMonitor/
├── LICENSE                  # GPL-3.0 full text (M0)
├── README.md
├── SPEC.md                  # this file
├── CMakeLists.txt
├── CMakePresets.json
├── core/                    # portable collectors (no Android deps)
│   ├── cpu/  mem/  net/  proc/  thermal/
│   ├── snapshot.h           # immutable snapshot types
│   └── procfs_root.h        # injectable root path for tests
├── app/                     # Android shell (NativeActivity, EGL, input)
├── ui/                      # ImGui screens/widgets/theme
├── third_party/             # vendored: imgui, implot (pinned commits)
├── tests/                   # doctest unit tests + /proc fixtures
├── android/                 # AndroidManifest.xml, res/ (icon, themes), packaging inputs
├── scripts/                 # build.sh, package_apk.sh, install.sh,
│                            # probe.sh, vm_setup_emulator.sh, ci_build.sh
├── docs/                    # VERSIONS.md, DEVICES.md, CAPABILITIES.md, QA_LOG.md
└── .github/workflows/ci.yml
```

## 6. UI specification (v1)

- **Layout:** top tab bar `CPU | MEM | NET | PROC | gear-icon`, content area
  below. Portrait and landscape both supported (landscape widens graph + list
  side by side). `resizeableActivity=true`; edge-to-edge handled or explicitly
  opted out at M5 (decide during polish, record here). Interim (2026-12-19):
  a density-scaled 48 dp bottom inset is applied as extra bottom
  WindowPadding, because NDK r30 exposes no WindowInsets C API to pure-native
  apps; replace with real insets when the edge-to-edge workstream lands.
- **Icons (user rule, permanent):** never use emojis or special Unicode
  symbols as icons. All icons are custom SVG sources committed under
  `assets/icons/`, rendered through the project's icon pipeline. Pipeline
  (fixed 2026-12-19): SVG source in `assets/icons/` -> `scripts/
  make_icon_font.py` (fontTools) bakes an icon-font TTF -> embedded header
  (`ui/icons/icon_font_data.h`) -> ImGui icon font; add SVGs and re-run the
  script to extend. Plain text labels and punctuation (·, °, %) are not icons
  and are unaffected.
- **Each tab:** headline numbers (big, monospace) on top, ImPlot history graph
  in the middle, detail rows/list at the bottom.
- **Theme:** dark, high-contrast, per-metric accent colors; btop-like density.
- **Process tab:** columns PID / NAME / STATE / CPU% / RSS / THREADS / UID,
  sortable by CPU% or RSS (default), top-N (~50) with scroll. An info line
  states the visibility scope (§7.4) on devices where it applies.
- **Settings overlay (⚙):** refresh interval, show/hide loopback, accent color,
  notification thresholds, capture/log actions (2026-12-20).
  v1: in-memory only (no persistence); persistence deferred per §4.1.
- **CPU frequency meter (2026-12-20):** per-core current MHz in the per-core
  grid (text and/or bar), cluster min/max summary, governor name; `-` where
  the kernel exposes nothing (common on emulators — honest, never fabricated).
- **Notifications (2026-12-20):** in-app alert list (queued timestamped
  events) rendered as an overlay panel; system notification delivery via pure
  JNI (`NotificationManager`, channels, API 26+; `POST_NOTIFICATIONS` runtime
  check on API 33+). Rules engine is pure C++: per-metric thresholds,
  edge-triggered fire/clear, per-rule cooldown. v1 limitation (documented in
  UI): no background monitoring — the process must be alive (no foreground
  service in v1).
- **About:** app version (build-stamped `openmonitor_version.h` via
  `configure_file`), "GPL-3.0-only", source URL, build NDK/commit info.

## 7. Data sources (authoritative list)

| Metric | Source | Notes |
|---|---|---|
| CPU util (total + per-core) | `/proc/stat` | jiffy deltas between ticks; `cpu0..cpuN` lines |
| CPU freq / governor | `/sys/devices/system/cpu/cpu*/cpufreq/{scaling_cur_freq,scaling_max_freq,scaling_governor}` | group by policy/cluster; best-effort readability |
| Load average | `/proc/loadavg` | |
| Context switches / interrupts | `/proc/stat` (`ctxt`, `intr` lines) | rates |
| Temperatures | `/sys/class/thermal/thermal_zone*/{type,temp}` | filter zones whose `type` contains cpu/soc; names vary per OEM; often readable, never required |
| RAM | `/proc/meminfo` | `MemTotal, MemFree, MemAvailable, Buffers, Cached, SReclaimable, Shmem, Committed_AS`; **used = MemTotal − MemAvailable** |
| Swap / zram | `/proc/meminfo` + `/proc/swaps` | zram devices appear as swap on most Android devices |
| VM stats | `/proc/vmstat` | pgpgin/pgpgout etc. (detail view) |
| Per-process mem | `/proc/<pid>/status` (`VmRSS`) | only for pids visible to us (§7.4) |
| Network per-iface | `/proc/net/dev` | rx/tx bytes/packets/errors/drops → rates via deltas; `lo` hidden by default |
| TCP overview | `/proc/net/tcp` | established-connection count (best-effort) |
| Processes | `/proc/<pid>/{stat,comm,cmdline,status}` | pid, state, utime/stime deltas → CPU%, threads, uid, name |
| Uptime | `/proc/uptime` | |
| GPU/NPU (foundation) | devfreq class `/sys/class/devfreq/*` (per device: cur_freq, min/max_freq, available_frequencies, cur_load, trans_stat, governor — each independently best-effort) + vendor paths: Adreno `/sys/class/kgsl/kgsl/{gpu_busy_percentage,gpu_frequency,proc/<pid>/mem}`; Mali fallback `/sys/devices/platform{,/soc}/*mali*/devfreq/*`, harvested only when the class shows no GPU | Name-token classification (gpu/adreno/kgsl/mali/pvr → GPU; npu/tpu → NPU; ddr/dmc/mem → DDR; cpu → CPU) is a documented heuristic. OEM-specific; readability varies — probe with `scripts/probe_gpu_npu.sh`; missing = honest empty state (§2). NPU compute stats have no public interface. |

**Rule:** every reader returns `optional`/error-typed results. A missing node
hides that metric; it never crashes or blocks other tabs.

### 7.4 Process visibility constraint (Android 8+) — read this

Android mounts `/proc` with `hidepid=2` (exemption group `gid=3009`,
`AID_READPROC`, held by privileged processes like the adb shell — which is why
`adb shell ps -A` works). **An unprivileged app therefore only sees processes
of its own UID** — its main process plus anything sharing its UID/sandbox.

Consequences for the spec:

- The Process tab is honest about this: it lists everything the OS permits and
  shows a short info line ("showing processes visible to this app; full list
  requires root") on affected builds. No fake data, no misleading emptiness.
- On Android < 8 (below minSdk, irrelevant) and on rooted/Shizuku-bridged
  setups, more may be visible — the UI simply renders what the enumeration finds.
- `scripts/probe.sh` records the actual visibility per test device into
  `docs/CAPABILITIES.md` before M5 sign-off.
- Future (post-v1, not specced): optional Shizuku integration for a full list.

## 8. Licensing & distribution

- **Project license: GPL-3.0-only.** Full text in `LICENSE`; SPDX identifier
  header in every source file:
  ```cpp
  // SPDX-License-Identifier: GPL-3.0-only
  // SPDX-FileCopyrightText: 2026 OpenMonitor contributors
  ```
- **Dependency policy:** only MIT/BSD/Apache-2.0/public-domain dependencies
  (all GPL-3.0-compatible in the one-way direction). Vendored, pinned commits
  under `third_party/`, license texts shipped. No proprietary blobs, ever —
  this also keeps F-Droid eligibility clean.
- **Permissions:** exactly one `uses-permission` entry is allowed —
  `POST_NOTIFICATIONS` (2026-12-20 exception, §1 principle 3). CI asserts the
  manifest contains no other permissions on every build.
- **Commit hygiene (user rule, permanent):** no deanonymizing information in
  repo content or git history — no real names or personal emails (commits use
  a neutral project identity), no home-network IPs/hostnames/internal paths,
  no personal device details. Internal details live in private notes; the
  repo stays publish-safe at all times.
- **Repo visibility:** private during development (default), made public at
  F-Droid submission (source availability required). Confirm at M0 (§13).
- **F-Droid readiness (M6 stretch):** fastlane metadata (title/summary/
  description/screenshots), reproducible-build notes (pinned NDK, no
  timestamps), anti-features: none.
- **Installation channels — Obtainium-first (user requirement, 2026-12-19):**
  the app must be directly installable and updatable via Obtainium from the
  project's GitHub releases:
  - Every release ships **exactly one APK asset: a signed universal APK**
    (all ABIs in one file — arm64-v8a, x86_64, + armeabi-v7a if included),
    named `OpenMonitor-v<version>-universal.apk`. A single universal asset
    means no APK-picker prompt in Obtainium, silent background updates work,
    and no per-user regex/arch filter is needed. Per-ABI assets are optional
    extras but must not be the primary asset.
  - **Semver tags** `vX.Y.Z`; tag == manifest `versionName`; `versionCode`
    strictly increasing per release (Obtainium update detection).
  - **One stable signing key across all releases** — Android refuses updates
    across differing signatures. Dedicated release key, user-managed, fed to
    CI as secrets; the debug key is for internal adb builds only. Rotating
    the key forces reinstall — treat it as permanent like the package id.
  - **Tag-triggered CI release workflow:** on `v*` tag → build → package
    universal APK → sign → `sha256sum` → `gh release create` with APK +
    checksums. Every tag is automatically Obtainium-installable.
  - While the repo is **private**, Obtainium clients need a GitHub PAT
    configured (or use `adb install` for internal testing); once public, the
    plain repo URL works.
  - **F-Droid caveat (M6):** F-Droid/IzzyOnDroid builds are signed with
    *their* key → they cannot update across sources over a GitHub-signed
    install (Android signature clash). Users pick one channel; Obtainium can
    track either (GitHub releases, or F-Droid/IzzyOnDroid once listed).

## 9. Risks & mitigations

| Risk | Mitigation |
|---|---|
| OEM kernel `/proc`//`/sys` variance (Samsung/Xiaomi/etc.) | Capability probe (§10) per device; graceful degradation rule (§7); never hard-fail |
| Process visibility limited (§7.4) | Honest UI + docs; probe records reality per device |
| Thermal/cpufreq nodes SELinux-restricted on some builds | Best-effort readers; UI hides unavailable metrics |
| ImGui/ImPlot vendored drift | Pin exact commits; upgrade only via deliberate PR |
| NDK upgrade breakage | Pin version; CI builds against the pin; upgrades tested on VM first |
| 16 KB page alignment | NDK r28+ default + CI `llvm-objdump` assertion |
| Emulator ≠ device behavior | Test pyramid: host → VM emulator → both physical devices (§11) |
| Battery drain from sampling | 1 Hz default, sampler paused on `onPause`, cheap reads only; app measures itself (dogfooding: its own CPU tab shows its usage; budget < 0.5% of one core idle) |

## 10. Capability probe

`scripts/probe.sh` runs on a target (via `adb shell`) and dumps readability +
content samples of every node in §7, plus `mount | grep proc` (hidepid check),
`getprop ro.build.version.sdk`, thermal zone list, cpufreq policies, interface
list. Output is appended to `docs/CAPABILITIES.md` per device. **Run on the VM
emulator and both physical devices in M0, and re-run at every milestone gate.**

`scripts/probe_gpu_npu.sh` does the same for the GPU/NPU foundation nodes:
every `/sys/class/devfreq` entry with the collector's per-device node set, the
Adreno kgsl vendor path (busy %, frequency, per-pid memory), and the Mali
platform fallback dirs. Append its output to `docs/CAPABILITIES.md` alongside
`probe.sh`.

## 11. Testing strategy

### 11.1 Test pyramid

1. **Host unit tests (VM server + CI):** `core/` parsers against recorded
   `/proc` fixtures (captured from real devices/emulator via probe). Framework:
   **doctest** (single-header, MIT). `ctest` runnable natively on Linux — no
   device needed. Fixture corruption cases (missing fields, weird values) are
   first-class tests.
2. **VM emulator (primary pre-device target):** x86_64 AVD, API 37 primary
   (+ API 26 and 34 coverage images per §11.3), headless (`-no-window`),
   snapshots for fast boot; AVD disk on shared NAS storage (user rule,
   see §11.3). `scripts/vm_setup_emulator.sh`
   provisions: KVM check → cmdline-tools → system image → AVD → headless run →
   `adb` connect. Full app QA here before any physical device sees a build.
3. **Physical devices (2×):** final gate per milestone. Checklist in
   `docs/QA_LOG.md`: install & launch, logcat clean (no F/E from our tag), each
   tab's values cross-checked against `adb shell` reference commands
   (`cat /proc/stat`, `top -n 1`, `cat /proc/net/dev`, ...), rotate,
   background/foreground ×10, 30-min soak (RSS stable, no fd leak), perf budget.

### 11.2 CI (GitHub Actions)

- `host-test`: cmake + ctest + clang-tidy on every push/PR.
- `android-build`: pinned NDK (downloaded from dl.google.com, cached), builds
  all ABIs, runs the packaging script, asserts zero-permission manifest +
  16 KB alignment, uploads debug APK artifacts.
- Optional phase 2: self-hosted runner on the VM server for emulator smoke
  tests (the VM server was offered for exactly this).

### 11.3 Test devices

| Device | Role | Details |
|---|---|---|
| VM server (KVM host) | build host + headless emulator + host tests | **KVM verified 2026-12-18** (SVM flag, `kvm_amd` loaded, `/dev/kvm` usable without root); 32C/32T, ~124 GiB free RAM. Emulator + SDK provisioned by `scripts/vm_setup_emulator.sh` (M0). SDK/emulator are proprietary *test tooling* — never shipped in the APK. **All VM disks — including the emulator AVD — live on shared NAS storage over the VM server's 10G uplink** (user rule 2026-12-18); if AVD-on-NFS I/O underperforms, fall back to a local AVD disk and record it here |
| Device 1 — Google Pixel 10 Pro XL, GrapheneOS | physical QA — hardened AOSP baseline | Android 17 (API 37) — user-confirmed Dec 2026; no GMS (the app must never depend on Play services — it doesn't); F-Droid ships on GrapheneOS = natural install path; recent kernel, stock-like SELinux policy. Large screen (sw≥600dp): Android 17 removes orientation/resizability opt-outs — the flexible UI spec (§6) already covers this |
| Device 2 — Samsung Galaxy XCover 5 (SM-G525F) | physical QA — heavy OEM variance | Android 14 (API 34, its final major version), One UI 6.x, Exynos mid-range — different OEM kernel (thermal/cpufreq node naming), small HD+ display (UI density). API 34 < targetSdk 37 → runs in compat mode; Android 15–17-only behavior (e.g. edge-to-edge enforcement) is testable on the emulator only |

Goal: support as many devices as possible (user). Beyond the two owned devices,
the API-level matrix (min 26 / 34 / 37) on emulators plus post-release community
reports widen coverage; exact OS builds on owned devices get confirmed by the
M0 probe (`docs/DEVICES.md`).

## 12. Milestones & acceptance criteria

| # | Milestone | Acceptance criteria |
|---|---|---|
| **M0** | Skeleton & pipeline | GitHub repo created; LICENSE + SPDX headers; CMake builds host core + `libopenmonitor.so`; packaging script produces installable debug APK; CI green; "OpenMonitor v0 (build info)" screen launches on emulator **and both devices**; probe run on all three targets; `docs/DEVICES.md` filled |
| **M1** | Core collectors + CPU tab | cpu/mem/net parsers with fixture tests green on host; CPU tab: per-core graph, freq, governor, load, temps (where available); values match `adb shell` references within tolerance on all three targets |
| **M2** | Memory tab | meminfo/swap/zram views + history graph; used-memory convention documented; top-consumers list (visible scope) |
| **M3** | Network tab | per-interface rates/totals/errors graph; loopback toggle; established-count detail |
| **M4** | Process tab | incremental scanner; sortable list; visibility info line; probe results recorded; no crash with 0 or 500 visible pids |
| **M5** | Polish & release candidate | settings overlay; about screen; icon; perf pass (self-CPU < 0.5% of one core @1 s idle; 30-min soak clean on both devices); ASan build clean; edge-to-edge decision recorded; **Obtainium gate:** tag-triggered release workflow produces the signed universal APK + GitHub release (APK + sha256), and an Obtainium install/update is verified on the emulator and the Pixel |
| **M6** (stretch) | v0.1.0 + F-Droid | signed release APK; fastlane metadata; repo made public; F-Droid submission prepared |

Definition of done for v1.0: M0–M5 complete, QA log green on all three targets,
license/permission invariants asserted by CI.

**Post-M5 additions (2026-12-20, user):** CPU frequency meter, notification
system, GPU/NPU tab foundation — tracked as issues, landing in 0.4.x with the
same gates (host tests → emulator → devices).

## 13. Open questions (answer before/at M0)

1. **Name:** keep *OpenMonitor* as the app name, or something shorter for the
   launcher label? (Working title: OpenMonitor.)
2. **Package/app id:** ~~`io.github.<username>.openmonitor`~~ — rejected
   2026-12-18 (user rule: no GitHub handle/username in the package name).
   **Proposed default: `org.openmonitor`** (no known collision found);
   alternatives: `app.openmonitor`, `dev.openmonitor`, or a domain-based id
   if you own one. ⚠ The id is permanent after first release (update path +
   F-Droid identity) — confirm before M0 packaging. The GitHub *repo* name
   is decoupled from the app id.
3. **Repo visibility:** private during development (default assumption, matches
   your other repos) → public at F-Droid submission. OK?
4. ~~**Device matrix**~~ — **resolved 2026-12-18:** Pixel 10 Pro XL
   (GrapheneOS, Android 16-based) + Samsung Galaxy XCover 5 (Android 14,
   One UI); goal = widest device support (see §11.3). Exact OS builds
   confirmed by the M0 probe.
5. **armeabi-v7a:** ship in v1 or arm64-only? (Default: arm64 + x86_64.)
6. ~~**VM server:** confirm it has KVM~~ — **resolved 2026-12-18:** KVM
   verified on the VM server; specs + disk-placement rule in §11.3.

## Appendix A — Key manifest shape (for M0)

```xml
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="org.openmonitor"
    android:versionCode="1" android:versionName="0.0.1">
  <uses-sdk android:minSdkVersion="26" android:targetSdkVersion="37"/>
  <!-- NOTE: only POST_NOTIFICATIONS is permitted as uses-permission (§1, §8);
       CI asserts no others -->
  <application android:label="OpenMonitor"
               android:icon="@mipmap/ic_launcher"
               android:allowBackup="true">
    <activity android:name="android.app.NativeActivity"
              android:exported="true"
              android:configChanges="orientation|screenSize|keyboardHidden"
              android:resizeableActivity="true">
      <meta-data android:name="android.app.lib_name" android:value="openmonitor"/>
      <intent-filter>
        <action android:name="android.intent.action.MAIN"/>
        <category android:name="android.intent.category.LAUNCHER"/>
      </intent-filter>
    </activity>
  </application>
</manifest>
```

## Appendix B — Packaging pipeline sketch (for M0)

```bash
# 1. native libs per ABI (NDK toolchain; see scripts/build_android.sh)
NDK="$PINNED_NDK" scripts/build_android.sh arm64-v8a x86_64 armeabi-v7a
# 2. resources + base APK (aapt2; manifest + app/res from the scaffold)
aapt2 compile --dir app/res -o build/res.zip
aapt2 link -o build/base.apk --manifest app/AndroidManifest.xml \
    -I "$SDK/platforms/android-37/android.jar" \
    -R build/res.zip --auto-add-overlay
    # SDK platform jar: sdkmanager 'platforms;android-37' (matches targetSdk)
# 3. merge ALL ABI lib trees into ONE universal APK, each at
#    lib/<abi>/libopenmonitor.so  (arm64-v8a, armeabi-v7a, x86_64)
# 4. align (16 KB pages) + sign
zipalign -p 16 build/base.apk build/aligned.apk
apksigner sign --ks "$RELEASE_KEYSTORE" build/aligned.apk   # release key from CI secrets
#    -> OpenMonitor-v<version>-universal.apk  (the sole release asset, §8)
sha256sum OpenMonitor-v*-universal.apk > checksums.txt
adb install -r OpenMonitor-v*-universal.apk
```

**Universal = the same pipeline with every ABI's `.so` tree in one APK.**
The tag-triggered release workflow (§8) does build → sign → sha256 →
`gh release create`. Internal/debug builds use a local debug keystore
instead of the release key — but note that debug-signed and release-signed
installs cannot update over each other either (different signatures).
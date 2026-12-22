<!-- SPDX-License-Identifier: GPL-3.0-only -->
<!-- SPDX-FileCopyrightText: 2026 OpenMonitor contributors -->

# Emulator test environment (VM server)

The VM server runs the project's **primary pre-device test target**
(SPEC.md §11.1/§11.3): a headless Android emulator on KVM, provisioned
entirely at user level (no root, no system package manager), with its AVD
disk on the shared NAS array per the user rule (all VM disks live in a
`VMs/` folder on the array, one folder per VM — see `VMs/README.md` on the array).

Provisioned: 2026-12-19. Verified: emulator boots, `adb` reachable from the
desktop over an ssh tunnel.

## VM naming

Permanent user rule: VMs are named after the **OS / hardware / purpose**, never
after the project that happens to consume them. Example: a Windows 11 VM that
exists to run Teams is named for Win11/Teams (`win11-teams`), not for whatever
project uses it. This keeps the inventory self-describing and stable as projects
come and go.

- Shape: `<os>-<arch>-<purpose>[-<instance>]` where useful.
- Core-count QA emulators (below): `android17-x86_64-coreqa-<N>c`
  (OS=android17, arch=x86_64, purpose=core-count QA, N=guest cores).
- The two original AVDs were named after the project (`openmonitor`,
  `openmonitor-2`). Proposed purpose-based replacements — **not applied yet**,
  they are in active use and renaming is a user/parent decision:
  - `openmonitor`   -> `android17-x86_64-qa-1`
  - `openmonitor-2` -> `android17-x86_64-qa-2`

## Provisioned stack (all under `$HOME` on the VM host)

| Component | Version / build | Location |
|---|---|---|
| Temurin JDK | 17.0.21.1+2 | `~/jdk-17/` |
| Android cmdline-tools | 24.0 (build 17093898) | `~/android-sdk/cmdline-tools/latest/` |
| Android Emulator | 37.3.10 | `~/android-sdk/emulator/` |
| Platform tools (adb) | 37.0.3 | `~/android-sdk/platform-tools/` |
| System image | `system-images/android-37.2/default/x86_64` (8.0.0) | `~/android-sdk/system-images/` |
| User-level shared-lib shims | libbsd 0.12.2, libmd 1.3.0 (extracted from distro packages) | `~/om-libs/` |
| Emulator log | — | `~/.local/state/om-emulator/emulator.log` |

API level notes: `android-37` stable images ship as point releases; the
newest stable one (**37.2**, `default` AOSP flavor, x86_64) is installed.
Guest reports `ro.build.version.sdk=37`, `ro.build.version.release=17`
(Android 17) — matches the project's targetSdk (SPEC.md §3).

### Why the `~/om-libs` shims exist

The emulator launcher links `libbsd.so.0`/`libmd.so.0`, which are not
installed on this minimal distro image. With no root access the libraries
were extracted from the distro's own packages into `~/om-libs/` and are put
on `LD_LIBRARY_PATH` by the `vm om` launcher (see below). The headless qemu
binary itself resolves fully against the SDK's bundled `lib64/`.

## AVD

- Name: `openmonitor`, device definition: `pixel_6` (1080x2400, 420 dpi).
- `ANDROID_AVD_HOME=<VMs dir>/openmonitor-emulator` — the AVD disk
  lives on the NAS per the user rule (SPEC.md §11.3). NFS-backed AVD tested
  working: cold boot ~50 s, warm boot ~10 s, no file-locking or I/O errors.
- Launch flags: `-no-window -no-audio -no-boot-anim -gpu swiftshader_indirect`
  (software GL; supports GLES3 as required by SPEC.md §4.2).

## Core-count QA emulators (coreqa)

Four headless emulators (provisioned 2026-12-20) to exercise the app's handling
of different guest core counts (modern phones: up to 12; most 4-8). Same
`pixel_6` profile + `android-37.2/default/x86_64` image as the primary AVD;
AVD disks on the NAS Speed array (one folder per VM, created via the NFS mount),
state dirs under `~/.local/state/<name>`. Managed with
`vm coreqa <N> start|stop|status|logs` (N in 4/6/8/12); tunneled from a desktop
with `scripts/tunnel_emulator.sh coreqa-<N>`.

| cores | AVD name                    | console | adb  | local tunnel | `nproc` on device |
|-------|-----------------------------|---------|------|--------------|-------------------|
| 4     | `android17-x86_64-coreqa-4c`  | 5558    | 5559 | 15557        | 4  (matches)      |
| 6     | `android17-x86_64-coreqa-6c`  | 5560    | 5561 | 15558        | 6  (matches)      |
| 8     | `android17-x86_64-coreqa-8c`  | 5562    | 5563 | 15559        | 6  (CAPPED, see below) |
| 12    | `android17-x86_64-coreqa-12c` | 5564    | 5565 | 15560        | 6  (CAPPED, see below) |

### The emulator's hard 6-core cap (x86/x86_64)

The Android emulator's x86/x86_64 glue code caps every AVD at **6 cores** —
`external/qemu/android-qemu2-glue/main.cpp`:

```c
if ( hw -> hw_cpu_ncore > 6 ) {
    dwarning ( "Emulator does not support more than 6 cores. "
               "Number of cores set to 6" );
    hw -> hw_cpu_ncore = 6;
}
```

"No AVD ever gets more than 6 cores" for x86/x86_64 targets (the `-cores` flag
validates 1-64, but this glue check clamps to 6; Arm64 builds are exempt, but no
Arm64 image/host is available here). Consequence: the `coreqa-8c` and
`coreqa-12c` instances boot and run normally but report `nproc=6`, not 8/12 —
verified on-device (`nproc`, `grep -c '^cpu[0-9]' /proc/stat` both = 6). This is
a fundamental emulator limitation, not a provisioning mistake; reaching 8/12
vCPUs would need a non-emulator QEMU/KVM guest or real hardware, which is out of
scope for this user-level emulator toolchain. The 4c/6c instances are the
distinct core counts available here.

## Lifecycle: `vm om <subcommand>`

The host's `~/.scripts/vm` libvirt domain manager was extended (backup:
`~/.scripts/vm.bak-20261218-om`) with an `om` subcommand group. It is
self-contained: no libvirt/sudo involvement.

| Subcommand | Behavior |
|---|---|
| `vm om start` | Idempotent headless launch (setsid-detached, log to `~/.local/state/om-emulator/emulator.log`); waits for `sys.boot_completed=1` (default timeout 300 s, `OM_BOOT_TIMEOUT`); reports sdk/release. |
| `vm om stop` | `adb emu kill` with timeout (default 30 s, `OM_STOP_TIMEOUT`), then TERM/KILL fallback. |
| `vm om status` | Emulator process state + adb device state + boot props + AVD home + log path. |
| `vm om logs [N]` | Tail of the emulator log (default 50 lines). |
| `vm om console` | Not available in headless mode — prints guidance instead. |

All required environment (`JAVA_HOME`, `ANDROID_HOME`/`ANDROID_SDK_ROOT`,
`ANDROID_AVD_HOME`, `PATH`, `LD_LIBRARY_PATH`) is set by the script itself —
do not rely on shell rc files.

Implementation note (pitfall found during provisioning): the launch must be
a *single* async command (`setsid nohup emulator … &`). Wrapping it in a
subshell or a `cd … && cmd &` AND-list leaves an intermediate bash
(list-runner) that inherits the calling shell's stdout and waits for the
emulator — which keeps any calling ssh session open forever.

## Desktop access (adb over ssh tunnel)

From a desktop with `adb` installed, the repo helper `scripts/tunnel_emulator.sh`
forwards a chosen emulator's adb port and connects (the SSH target comes from the
`SSH_HOST` env var — no hostnames/IPs are recorded in the repo):

```sh
SSH_HOST=<vm-host> scripts/tunnel_emulator.sh [TARGET]
# TARGET: openmonitor (default, 15555->5555) | openmonitor-2 (15556->5557)
#         | coreqa-4 (15557->5559) | coreqa-6 (15558->5561)
#         | coreqa-8 (15559->5563) | coreqa-12 (15560->5565)
```

Equivalently by hand: `ssh -f -N -L <local>:localhost:<adb-port> <vm-host>` then
`adb connect localhost:<local>`; use `adb -s localhost:<local> …` for targeted
commands. On the VM host the emulator console port is `<adb-port>-1` (e.g. the
primary AVD's console is 5554, adb 5555). `vm list` prints each emulator's
running state plus its tunnel/connect line.

## Re-provisioning summary

1. JDK 17 tarball (Adoptium API) → `~/jdk-17`.
2. cmdline-tools zip (build number from
   `https://dl.google.com/android/repository/repository2-3.xml`) →
   `~/android-sdk/cmdline-tools/latest/` (remember: `chmod +x bin/*` — zip
   extraction drops exec bits; no `unzip` on the host, use Python zipfile).
3. `sdkmanager --install "platform-tools" "emulator"
   "system-images;android-37.2;default;x86_64"` (licenses: the current
   cmdline-tools accept them implicitly; `--licenses` is deprecated).
4. `avdmanager create avd -n openmonitor -k
   "system-images;android-37.2;default;x86_64" -d pixel_6` with
   `ANDROID_AVD_HOME` pointing at the NAS folder.
5. Extract libbsd/libmd into `~/om-libs` if the launcher reports them
    missing; then manage via `vm om start`.

## Interactive session tooling (`scripts/emulator_session.sh`)

`tunnel_emulator.sh` only opens the tunnel and connects. For the actual
iteration loop on top of it (shell / logcat / screenshots), use
`scripts/emulator_session.sh`: it ensures the tunnel is up (delegating to
`tunnel_emulator.sh`) and then runs session subcommands against
`localhost:<local-port>`. Its TARGET table mirrors `tunnel_emulator.sh` —
keep both in sync when the fleet changes.

```sh
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 status
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 shell
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 logcat
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 logcat-bg   # persistent capture
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 screencap
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 screenloop 5
SSH_HOST=<vm-host> scripts/emulator_session.sh coreqa-8 scrcpy
```

Subcommands: `open` (idempotent tunnel + adb connect), `status`, `shell`,
`logcat [filter...]` (foreground, tee'd to a timestamped file),
`logcat-bg` / `logcat-stop` (detached persistent capture), `screencap
[out.png]` (one-shot `adb exec-out screencap -p`), `screenloop [secs]` /
`screenloop-stop` (background screenshot loop), `scrcpy`.

All session artifacts land under `OM_SESSION_LOGDIR` (default
`~/.local/state/om-sessions`) as timestamped files:
`logcat-<TARGET>-<YYYYmmdd-HHMMSS>.log`, `shot-<TARGET>-<ts>.png`,
`loop-<TARGET>-<ts>-NNNN.png` — nothing is lost between iterations.

### Visual access: scrcpy vs screenshot loop

`scrcpy` is not installed on the desktop. It rides on top of adb, so the
existing tunnel is enough — install once, then
`scripts/emulator_session.sh <TARGET> scrcpy` (equivalent to
`scrcpy -s localhost:<local-port>`):

```sh
sudo apt install scrcpy   # Debian/Ubuntu
sudo dnf install scrcpy   # Fedora
sudo pacman -S scrcpy     # Arch
brew install scrcpy       # macOS
```

Without scrcpy (or for scripted capture), use the screenshot fallback:
`screenloop` writes periodic PNGs in the background (stop with
`screenloop-stop`); `screencap` is the one-shot. Both need no extra tooling.

Reminder: `adb emu` console commands do NOT work over the tunnel — run them
on the VM host itself.

## ARM64 emulation feasibility — negative result (2026-12-20)

Task: build phone + tablet form-factor test environments as **arm64
guests** on the VM host (x86_64, KVM). Investigated exhaustively; this is
**categorically not possible** with the current Android emulator toolchain.
Recorded so the investigation is not re-spent.

### What was provisioned

- `sdkmanager --install "system-images;android-37.2;default;arm64-v8a"`
  (~1.0 GB download, ~2.7 GB unzipped).
- Two AVDs via `avdmanager` (naming convention `<os>-<arch>-<purpose>`):
  - `android17-arm64-qa-phone` — `pixel_6`, 1080x2400 @ 420 dpi,
    `hw.cpu.arch=arm64`, `hw.cpu.ncore=4`.
  - `android17-arm64-qa-tablet` — `pixel_tablet`, 2560x1600 @ 320 dpi
    (= 800 dp smallest width, satisfies the tablet `sw>=600dp` class),
    same CPU settings.

### Result: the launcher refuses before emulation starts

Every launch variant fails in ~25 ms wall time (measured via `date +%s%N`
arithmetic; `/usr/bin/time` is absent on the host):

```
INFO         | Android emulator version 37.3.10.0 (build_id 16970787) (CL:N/A)
INFO         | Graphics backend: gfxstream
INFO         | Found systemPath .../system-images/android-37.2/default/arm64-v8a/
FATAL        | Avd's CPU Architecture 'arm64' is not supported by the QEMU2
             emulator on x86_64 host. System image must match the host
             architecture.
```

Variants tried — all identical FATAL, 23-25 ms:

| Variant | Flags | Result |
|---|---|---|
| TCG intent | `-no-accel -cores 8 -gpu swiftshader_indirect -no-window -no-audio -no-boot-anim` | same FATAL |
| no GPU | `-accel off -gpu off -no-window -no-audio` | same FATAL |
| explicit arch | `-avd-arch arm64` / `aarch64` / `arm` | same FATAL (flag exists — "use a specific target architecture" — but does not bypass the host-arch gate) |

The check is compiled into the `emulator` launcher binary: no env-var or
flag override exists (verified via `strings` on the binary and
`emulator -help`). The error string sits next to `"CPU Architecture '%s' is
not supported by the QEMU2 emulator, (the classic engine is deprecated!)"` —
i.e. cross-architecture guests were a feature of the removed QEMU1 "classic"
engine. QEMU2 on an x86_64 host runs x86/x86_64 guests only.

The SDK ships `emulator/qemu/linux-x86_64/qemu-system-aarch64-headless`,
but the launcher refuses to invoke it for an arm64 AVD on an x86 host;
driving it manually is unsupported (Android's QEMU is a patched
ranchu/goldfish machine and the launcher assembles the full device model —
kernel, drives, console, GPU pipe). Not pursued, per the task rule against
forcing unsupported configurations.

### Version sweep (no escape hatch)

| Channel | emulator version | arm64-on-x86 result |
|---|---|---|
| stable (default) | 37.3.10 (build_id 16970787) | FATAL (above) |
| canary (`--channel=3`) | 37.4.4 (build_id 17187113) | **same FATAL, 25 ms** (probed against the stable SDK root + image; probe AVD deleted afterwards) |
| preview | 37.1.x | not installed — same QEMU2 lineage; the gate is compiled into the launcher, so a version bump within this lineage does not change it |

No older emulator is obtainable via the tooling, and none could boot an
android-37.2 image regardless.

### Consequences and cleanup

- Boot-time / adb-responsiveness / screencap measurements for an arm64
  guest are **N/A** — the guest never starts. The arm64 exemption from the
  6-core cap (see above) is moot on this host.
- The two AVD folders (metadata only — never booted, no disk images) were
  removed from the NAS `VMs/` folder together with their state dirs; the
  throwaway probe AVD and the canary SDK root were deleted after the probe.
- The arm64 system image is **kept** in `~/android-sdk/system-images/`
  (2.7 GB): harmless, and makes a re-probe after a future emulator update a
  one-command affair. Remove with
  `sdkmanager --uninstall "system-images;android-37.2;default;arm64-v8a"`.
- Reserved port plan (intentionally **not** wired into
  `scripts/tunnel_emulator.sh` — dead entries would mislead): phone console
  5566 / adb 5567 -> tunnel 15561; tablet console 5568 / adb 5569 ->
  tunnel 15562. If an arm64 host ever appears, these reservations and the
  `vm om` env-var pattern (`OM_AVD_NAME` / `OM_EMU_PORT` / ...) extend
  directly.

### Alternatives (priority order)

1. **Real ARM64 Android device** (recommended). The device QA loop already
   exists: `adb install -r` the arm64 APK,
   `adb shell am start -n org.openmonitor/android.app.NativeActivity`,
   `adb exec-out screencap -p` for visual capture.
2. **ARM64 cloud instance with KVM** (e.g. AWS Graviton, GCP T2A). The same
   provisioning recipe as this doc yields a full-speed arm64 emulator
   (arm64 image on arm64 host = KVM acceleration, no TCG penalty); the
   `vm om` script pattern and the tunnel script transfer unchanged.
3. **x86_64 fleet for functional QA + artifact-level verification for
   arm64.** The existing six-instance fleet covers functional/visual QA;
   the arm64 build path is verified at the artifact level (below). Runtime
   verification on arm64 is deferred to option 1 or 2.

### arm64 artifact verification (build-level, this repo)

`scripts/build_android.sh arm64-v8a` + `scripts/package_apk.sh arm64-v8a`
(NDK r30, local toolchain) produce
`build/apk/openmonitor-debug-arm64-v8a.apk` (~5.9 MB). Verified 2026-12-20:

- `lib/arm64-v8a/libopenmonitor.so` — ELF64, `Machine: AArch64`
  (llvm-readelf); all LOAD segments 16 KB-aligned (`align=0x4000`).
- `classes.dex` — 640-byte stub (the Android 17 native-only APK workaround).
- `apksigner verify` — passes (V3 signature, debug cert);
  `zipalign -c -P 16 -v 4` — "Verification successful" (`.so` at 16384).
- Install/launch/screenshot verification on an arm64 target: **not
  performed** — requires option 1 or 2 above.

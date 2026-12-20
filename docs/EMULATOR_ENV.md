<!-- SPDX-License-Identifier: GPL-3.0-only -->
<!-- SPDX-FileCopyrightText: 2026 OpenMonitor contributors -->

# Emulator test environment (VM server)

The VM server runs the project's **primary pre-device test target**
(SPEC.md §11.1/§11.3): a headless Android emulator on KVM, provisioned
entirely at user level (no root, no system package manager), with its AVD
disk on the shared NAS Speed array per the user rule (all VM disks live on
`/mnt/nas/VMs/`, one folder per VM — see `VMs/README.md` on the array).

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
- `ANDROID_AVD_HOME=/mnt/nas/VMs/openmonitor-emulator` — the AVD disk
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
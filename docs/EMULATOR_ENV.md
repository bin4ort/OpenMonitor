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

From a desktop with `adb` installed:

```sh
ssh -f -N -L 15555:localhost:5555 <vm-host>   # tunnel guest adb port
adb connect localhost:15555
adb devices                                    # -> localhost:15555  device
```

Use `adb -s localhost:15555 …` for targeted commands. The emulator console
port is 5554 on the VM host (5555 when tunneled as above).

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
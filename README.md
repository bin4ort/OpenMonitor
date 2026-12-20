# OpenMonitor

Full-screen system monitor for Android — `btop`-style, free software
(GPL-3.0-only), and **zero-permission** by design.

OpenMonitor shows what your device is doing right now: CPU load per core,
memory and swap, network throughput, running processes, and battery state —
with clean, dense graphs. It never asks for permissions, contains no
trackers, and cannot access the network: everything stays on your device.

## Features

- **CPU** — total load plus a per-core grid of live sparklines, load
  averages, and frequency/temperature where the device exposes them.
- **Memory** — RAM and swap (zram-aware) usage with history, plus the
  largest consumers currently visible to the app.
- **Network** — interface throughput and totals. Modern Android (8.0+)
  blocks apps from reading per-interface counters, so this shows what is
  available and honestly dashes the rest.
- **Processes** — the processes the app is allowed to see. Android hides
  other apps' processes from unprivileged apps by design; OpenMonitor says
  so plainly instead of pretending otherwise.
- **Battery** — charge level, charging state, health, voltage, and a power
  estimate. Per-app battery history is not available to unprivileged apps
  and is not shown.

Unavailable values are always shown as `-` — OpenMonitor never invents
numbers.

## Install

Every release is a signed **universal APK** (`OpenMonitor-v<version>-universal.apk`)
for phones and tablets, 32/64-bit ARM and x86_64. Add this repository's URL
to [Obtainium](https://github.com/ImranR98/Obtainium) for automatic
updates, or download the APK from Releases and sideload it.

Requires Android 8.0 (minSdk 26) or newer.

## Privacy

- Zero runtime permissions — no internet, no storage, nothing to grant.
- No trackers, no analytics, no ads.
- Open source: [GPL-3.0-only](LICENSE).

## Notes

- Technical specification and data-source details: [SPEC.md](SPEC.md).
- Known limitations and open work: tracked as issues on this repository.
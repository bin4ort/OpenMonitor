#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Generic emulator-over-SSH tunnel: forward an emulator's adb port from a
# remote host to this machine, then connect with adb. Commit hygiene (SPEC.md
# section 8): no hostnames, IPs or aliases are recorded here — the target
# comes from the SSH_HOST environment variable.
#
# Usage: SSH_HOST=<your-vm> scripts/tunnel_emulator.sh
#   OM_TUNNEL_LOCAL_PORT     local port to bind       (default: 15555)
#   OM_TUNNEL_EMU_ADB_PORT   emulator adb port remote (default: 5555)
set -euo pipefail

SSH_HOST="${SSH_HOST:-localhost}"
LOCAL_PORT="${OM_TUNNEL_LOCAL_PORT:-15555}"
EMU_ADB_PORT="${OM_TUNNEL_EMU_ADB_PORT:-5555}"

echo "tunnel: localhost:${LOCAL_PORT} -> ${SSH_HOST}:localhost:${EMU_ADB_PORT} (emulator adb)"
ssh -f -N -L "${LOCAL_PORT}:localhost:${EMU_ADB_PORT}" "$SSH_HOST"
adb connect "localhost:${LOCAL_PORT}"
adb devices
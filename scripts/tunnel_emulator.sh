#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Emulator-over-SSH tunnel: forward an emulator's adb port from a remote host
# to this machine, then connect with adb. Commit hygiene (SPEC.md section 8):
# no hostnames, IPs or aliases are recorded here - the target comes from the
# SSH_HOST environment variable.
#
# Usage: SSH_HOST=<your-vm> scripts/tunnel_emulator.sh [TARGET]
#
#   TARGET selects a known emulator's port pair (local -> remote adb). The
#   default (no TARGET) is 'openmonitor', preserving the original behaviour.
#   OM_TUNNEL_LOCAL_PORT / OM_TUNNEL_EMU_ADB_PORT override any TARGET.
#
#   TARGET          local port -> remote adb port   emulator
#   -------------   ---------------------------     --------
#   openmonitor     15555 -> 5555                   AVD1 (primary test env)
#   openmonitor-2   15556 -> 5557                   AVD2 (second test env)
#   coreqa-4        15557 -> 5559                   core-count QA, 4 cores
#   coreqa-6        15558 -> 5561                   core-count QA, 6 cores
#   coreqa-8        15559 -> 5563                   core-count QA, 8 cores
#   coreqa-12       15560 -> 5565                   core-count QA, 12 cores
#
# Examples:
#   SSH_HOST=<your-vm> scripts/tunnel_emulator.sh            # openmonitor
#   SSH_HOST=<your-vm> scripts/tunnel_emulator.sh coreqa-8   # 8-core QA env
set -euo pipefail

SSH_HOST="${SSH_HOST:-localhost}"
TARGET="${1:-openmonitor}"

case "$TARGET" in
  openmonitor)   def_local=15555; def_adb=5555 ;;
  openmonitor-2) def_local=15556; def_adb=5557 ;;
  coreqa-4)      def_local=15557; def_adb=5559 ;;
  coreqa-6)      def_local=15558; def_adb=5561 ;;
  coreqa-8)      def_local=15559; def_adb=5563 ;;
  coreqa-12)     def_local=15560; def_adb=5565 ;;
  *)
    echo "tunnel: unknown TARGET '$TARGET'" >&2
    echo "        valid: openmonitor openmonitor-2 coreqa-4 coreqa-6 coreqa-8 coreqa-12" >&2
    exit 2
    ;;
esac

LOCAL_PORT="${OM_TUNNEL_LOCAL_PORT:-$def_local}"
EMU_ADB_PORT="${OM_TUNNEL_EMU_ADB_PORT:-$def_adb}"

echo "tunnel: localhost:${LOCAL_PORT} -> ${SSH_HOST}:localhost:${EMU_ADB_PORT} (target: ${TARGET})"
ssh -f -N -L "${LOCAL_PORT}:localhost:${EMU_ADB_PORT}" "$SSH_HOST"
adb connect "localhost:${LOCAL_PORT}"
adb devices
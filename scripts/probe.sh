#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Capability probe (SPEC.md sections 7 + 10): dump readability + samples of
# every /proc and /sys node OpenMonitor uses, plus hidepid check and SDK level.
# Run on a target via:  adb shell < scripts/probe.sh   (POSIX sh, no bashisms)
# Output is recorded per device in docs/CAPABILITIES.md.
echo "TODO(core): implement node list per SPEC.md section 7"

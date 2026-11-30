#!/usr/bin/env bash
# run-qemu.sh - boot the Dosewall QNX OS 8.0 image in QEMU (mkqnximage --run)
# and print the dashboard URL.
#
#   scripts/run-qemu.sh [x86_64|aarch64le] [--console]
#
# SPDX-License-Identifier: MIT
set -euo pipefail
ARCH="${1:-x86_64}"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO/build/qemu-$ARCH"
if [[ "${2:-}" == "--console" ]]; then
  exec mkqnximage --run            # QNX console in this terminal
fi
mkqnximage --run=-h                # headless, in the background
IP="$(mkqnximage --getip)"
echo "QNX target is up at $IP"
echo "  ssh root@$IP            (password: root - mkqnximage's deliberately insecure default)"
echo "  dashboard: http://$IP:8080/"

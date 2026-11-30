#!/usr/bin/env bash
# build-image.sh - build a QNX OS 8.0 QEMU image that boots straight into
# Dosewall, using the SDP's mkqnximage tool and its snippet mechanism.
#
#   source ~/qnx800/qnxsdp-env.sh
#   make && scripts/build-image.sh [x86_64|aarch64le]
#
# Result: build/qemu-<arch>/output/ (disk image + IFS). Boot it with
# scripts/run-qemu.sh. The guardian starts at boot and spawns the
# controller; copilotd and dashd follow (see image/post_start.custom).
#
# SPDX-License-Identifier: MIT
set -euo pipefail
ARCH="${1:-x86_64}"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$REPO/build/$ARCH"
IMG="$REPO/build/qemu-$ARCH"

: "${QNX_TARGET:?source qnxsdp-env.sh first}"
for b in dosewalld guardian copilotd dashd vmidle; do
  [[ -x "$BIN/$b" ]] || { echo "missing $BIN/$b - run: make ARCH=$ARCH"; exit 1; }
done

mkdir -p "$IMG"
cd "$IMG"
if [[ ! -d local/snippets ]]; then
  # first run creates local/ and output/ with mkqnximage's defaults
  mkqnximage --type=qemu --arch="$ARCH" --hostname=dosewall --build
fi

# Our binaries go into the system partition (/system/bin) ...
cat > local/snippets/system_files.custom <<SNIP
[uid=0 gid=0 perms=0755] bin/dosewalld = $BIN/dosewalld
[uid=0 gid=0 perms=0755] bin/guardian  = $BIN/guardian
[uid=0 gid=0 perms=0755] bin/copilotd  = $BIN/copilotd
[uid=0 gid=0 perms=0755] bin/dashd     = $BIN/dashd
[uid=0 gid=0 perms=0755] bin/vmidle    = $BIN/vmidle
SNIP
# ... and are started at the end of boot.
cp "$REPO/image/post_start.custom" local/snippets/post_start.custom
cp "$REPO/image/profile.custom" local/snippets/profile.custom

mkqnximage --type=qemu --arch="$ARCH" --hostname=dosewall --build
echo "Image ready in $IMG/output. Boot it with: scripts/run-qemu.sh $ARCH"

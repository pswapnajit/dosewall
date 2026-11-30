#!/usr/bin/env bash
# setup-sdp.sh - unattended install of QNX SDP 8.0 on an x86_64 Ubuntu host
# (e.g. the GitHub Codespace defined in .devcontainer/), following QNX's
# "Unattended installation on Linux" procedure.
#
#   scripts/setup-sdp.sh [path/to/qnx-setup-*.run]
#
# It asks for your myQNX email and password interactively. The password is
# only ever written to 0600 temp files (curl form field and a QSC
# @options_file, as QNX recommends, so it never appears on a command line or
# in the QSC log) and those files are deleted on exit.
#
# Prerequisite: a myQNX account with the free QNX Everywhere (non-commercial)
# licence accepted at https://www.qnx.com/products/everywhere/
#
# SPDX-License-Identifier: MIT
set -euo pipefail

QSC_DIR="${QSC_DIR:-$HOME/qnxinstall}"
SDP_DIR="${SDP_DIR:-$HOME/qnx800}"
SECRETS="$(mktemp -d)"
chmod 700 "$SECRETS"
trap 'rm -rf "$SECRETS"' EXIT

read -r -p "myQNX email: " MYQNX_USER
read -r -s -p "myQNX password (not echoed): " MYQNX_PASSWORD; echo
umask 077
printf '%s' "$MYQNX_PASSWORD" > "$SECRETS/pw"
printf -- '-myqnx.user\n%s\n-myqnx.password\n%s\n' "$MYQNX_USER" "$MYQNX_PASSWORD" > "$SECRETS/qsc.opts"
unset MYQNX_PASSWORD

# --- 1. QNX Software Center ---------------------------------------------------
QSC_CLT="$QSC_DIR/qnxsoftwarecenter/qnxsoftwarecenter_clt"
if [[ ! -x "$QSC_CLT" ]]; then
  RUN="${1:-}"
  if [[ -z "$RUN" ]]; then
    RUN="$(ls -1 "$HOME"/qnx-setup*.run "$PWD"/qnx-setup*.run 2>/dev/null | head -1 || true)"
  fi
  if [[ -z "$RUN" ]]; then
    echo "==> Logging in to myQNX to download the QNX Software Center installer"
    mkdir -p "$HOME/.qnx"
    curl -fsS --cookie-jar "$SECRETS/cookies" \
      --form-string "userlogin=$MYQNX_USER" --form "password=<$SECRETS/pw" \
      -X POST https://www.qnx.com/account/login.html -o /dev/null
    PAGE="$(curl -fsSL --cookie "$SECRETS/cookies" 'https://www.qnx.com/download/group.html?programid=29178')"
    URL="$(printf '%s' "$PAGE" | grep -oE 'href="[^"]*download[^"]*"[^>]*>[^<]*Linux Host' | head -1 | sed -E 's/^href="([^"]*)".*/\1/')"
    if [[ -z "$URL" ]]; then
      echo "Could not find the Linux installer link automatically."
      read -r -p "Paste the 'QNX Software Center ... Linux Hosts' Download Now link: " URL
    fi
    [[ "$URL" == http* ]] || URL="https://www.qnx.com${URL}"
    RUN="$HOME/qnx-setup-lin.run"
    curl -fL --cookie "$SECRETS/cookies" "$URL" -o "$RUN"
  fi
  chmod a+x "$RUN"
  echo "==> Installing QNX Software Center into $QSC_DIR (accepts the QSC EULA)"
  "$RUN" force-override disable-auto-start agree-to-license-terms "$QSC_DIR"
fi

# --- 2. Licence, 3. SDP 8.0 ----------------------------------------------------
echo "==> Syncing and activating your QNX Everywhere licence"
"$QSC_CLT" @"$SECRETS/qsc.opts" -syncLicenseKeys -activateAll -listLicenseKeys

echo "==> Mirroring package metadata"
"$QSC_CLT" @"$SECRETS/qsc.opts" -mirror

if [[ ! -f "$SDP_DIR/qnxsdp-env.sh" ]]; then
  echo "==> Installing QNX SDP 8.0 into $SDP_DIR (several GB, ~10-20 min)"
  "$QSC_CLT" @"$SECRETS/qsc.opts" -destination "$SDP_DIR" -installBaseline com.qnx.qnx800
fi

# virtio drivers etc. used by mkqnximage's QEMU images (no-op if present)
"$QSC_CLT" @"$SECRETS/qsc.opts" -destination "$SDP_DIR" \
  -installPackage com.qnx.qnx800.target.driver.virtio || true

echo
echo "QNX SDP 8.0 is installed in $SDP_DIR. Next:"
echo "  source $SDP_DIR/qnxsdp-env.sh && make && scripts/build-image.sh && scripts/run-qemu.sh"

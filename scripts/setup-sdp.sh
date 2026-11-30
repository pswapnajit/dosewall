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

MYQNX_USER="${MYQNX_USER:-}"
[[ -n "$MYQNX_USER" ]] || read -r -p "myQNX email: " MYQNX_USER
read -r -s -p "myQNX password (not echoed): " MYQNX_PASSWORD; echo
umask 077
# qnx.com drops about half of new connections from some cloud networks:
# retry everything that touches the network.
CURL_RETRY=(--retry 8 --retry-all-errors --retry-delay 3 --connect-timeout 20)
retry() { local n; for n in 1 2 3 4 5 6; do "$@" && return 0; echo "  (attempt $n failed, retrying in 10 s)"; sleep 10; done; return 1; }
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
    curl "${CURL_RETRY[@]}" -fsS -L --cookie-jar "$SECRETS/cookies" --cookie "$SECRETS/cookies" \
      --data-urlencode "userlogin=$MYQNX_USER" --data-urlencode "password@$SECRETS/pw" \
      https://www.qnx.com/account/login.html -o /dev/null || true
    URL="${QSC_URL:-https://www.qnx.com/download/download/79441/qnx-setup-2.0.4-202501021438-linux.run}"
    RUN="$HOME/qnx-setup-lin.run"
    curl "${CURL_RETRY[@]}" -fL --cookie "$SECRETS/cookies" "$URL" -o "$RUN"
    if ! head -c 2 "$RUN" | grep -q '#!'; then
      # Not a shell installer: login failed or the build moved. Find the current one.
      PAGE="$(curl "${CURL_RETRY[@]}" -fsSL --cookie "$SECRETS/cookies" 'https://www.qnx.com/download/feature.html?programid=79441' || true)"
      URL="$(printf '%s' "$PAGE" | grep -oE '/download/download/[0-9]+/qnx-setup-[^"]*linux\.run' | head -1)"
      [[ -n "$URL" ]] || { echo "myQNX login failed (check email/password) or the installer moved."; \
        echo "Download 'QNX Software Center ... Linux Hosts' by hand and run: $0 path/to/qnx-setup-*.run"; exit 1; }
      curl "${CURL_RETRY[@]}" -fL --cookie "$SECRETS/cookies" "https://www.qnx.com$URL" -o "$RUN"
      head -c 2 "$RUN" | grep -q '#!' || { echo "Installer download failed."; exit 1; }
    fi
  fi
  chmod a+x "$RUN"
  echo "==> Installing QNX Software Center into $QSC_DIR (accepts the QSC EULA)"
  "$RUN" force-override disable-auto-start agree-to-license-terms "$QSC_DIR"
fi

# --- 2. Licence, 3. SDP 8.0 ----------------------------------------------------
echo "==> Syncing and activating your QNX Everywhere licence"
retry "$QSC_CLT" @"$SECRETS/qsc.opts" -syncLicenseKeys -activateAll -listLicenseKeys

echo "==> Mirroring package metadata"
retry "$QSC_CLT" @"$SECRETS/qsc.opts" -mirror

if [[ ! -f "$SDP_DIR/qnxsdp-env.sh" ]]; then
  echo "==> Installing QNX SDP 8.0 into $SDP_DIR (several GB, ~10-20 min)"
  retry "$QSC_CLT" @"$SECRETS/qsc.opts" -destination "$SDP_DIR" -installBaseline com.qnx.qnx800
fi

# virtio drivers etc. used by mkqnximage's QEMU images (no-op if present)
retry "$QSC_CLT" @"$SECRETS/qsc.opts" -destination "$SDP_DIR" \
  -installPackage com.qnx.qnx800.target.driver.virtio || true

echo
echo "QNX SDP 8.0 is installed in $SDP_DIR. Next:"
echo "  source $SDP_DIR/qnxsdp-env.sh && make && scripts/build-image.sh && scripts/run-qemu.sh"

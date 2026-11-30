#!/usr/bin/env bash
# run-qemu.sh - boot the Dosewall QNX OS 8.0 image in QEMU (mkqnximage --run)
# and print the dashboard URL.
#
#   scripts/run-qemu.sh [x86_64|aarch64le] [--console] [--rt]
#
#   --console  run in the foreground with the QNX console in this terminal
#   --rt       real-time host tuning for measurements: pin each QEMU vCPU
#              thread to its own host CPU and run it at SCHED_FIFO 60, so
#              other host work can't deschedule the guest (needs sudo and
#              at least 4 host CPUs; the codespace in .devcontainer has 4)
#
# SPDX-License-Identifier: MIT
set -euo pipefail
ARCH="${1:-x86_64}"; shift || true
CONSOLE=0; RT=0
for a in "$@"; do
  case "$a" in --console) CONSOLE=1 ;; --rt) RT=1 ;; *) echo "unknown option $a"; exit 2 ;; esac
done
REPO="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO/build/qemu-$ARCH"
if [[ $CONSOLE == 1 ]]; then
  exec mkqnximage --run            # QNX console in this terminal
fi
mkqnximage --stop >/dev/null 2>&1 || true
# headless, fully detached from this shell
setsid mkqnximage --run=-h </dev/null >output/run.log 2>&1 &

for _ in $(seq 1 60); do [[ -s output/qemu.pid ]] && break; sleep 1; done
QPID="$(cat output/qemu.pid)"

IP=""
for _ in $(seq 1 60); do
  IP="$(mkqnximage --getip 2>/dev/null | tail -1 || true)"
  # fallback: newest DHCP lease from the bridge's dnsmasq
  [[ "$IP" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
    IP="$(awk '{print $1, $3}' /var/lib/misc/dnsmasq*.leases 2>/dev/null | sort -rn | head -1 | awk '{print $2}')"
  [[ "$IP" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]] && curl -s -m 2 -o /dev/null "http://$IP:8080/" && break
  sleep 2
done
if [[ $RT == 1 ]]; then
  # QEMU names no threads here, so find the vCPU threads as the N busiest
  # threads of the QEMU process (N = -smp), once the guest has booted.
  NV="$(tr '\0' ' ' < /proc/"$QPID"/cmdline | grep -oE -- '-smp [0-9]+' | awk '{print $2}')"
  NCPU="$(nproc)"
  i=0
  for tid in $(for t in /proc/"$QPID"/task/*; do
                 echo "$(awk '{print $14+$15}' "$t/stat") $(basename "$t")"; done |
               sort -rn | head -n "${NV:-2}" | awk '{print $2}' | sort -n); do
    host=$(( NCPU - 1 - i ))                    # vCPU0 -> last host CPU, ...
    sudo taskset -p -c "$host" "$tid" >/dev/null
    sudo chrt -f -p 60 "$tid"
    echo "vCPU thread $tid -> host CPU $host, SCHED_FIFO 60"
    i=$(( i + 1 ))
  done
fi
echo "QNX target is up at $IP"
echo "  ssh root@$IP            (password: root - mkqnximage's deliberately insecure default)"
echo "  dashboard: http://$IP:8080/"

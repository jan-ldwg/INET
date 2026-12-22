#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

backend=${1:-}
case "$backend" in
    xdp|p4|dpdk) ;;
    *) echo "Usage: bash run.sh xdp|p4|dpdk" >&2; exit 2 ;;
esac

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
if [[ $backend == p4 ]]; then
    p4c-bm2-ss -o "$work/nat64.json" nat64.p4
elif [[ $backend == dpdk ]]; then
    make
fi

# Both link endpoints live in a private network namespace.
sudo unshare --net bash -s -- "$backend" "$work" <<'LAB'
set -euo pipefail
backend=$1
work=$2

# Keep the kernel's own IPv6 traffic out of the translator.
sysctl -qw net.ipv6.conf.default.disable_ipv6=1
port_pair() {
    ip link add "$1" type veth peer name "$2"
    ip link set dev "$1" up
    ip link set dev "$2" up
}

port_pair s6 h6
port_pair s4 h4

wait_for() {
    local ready=$1
    for ((attempt = 0; attempt < 100; ++attempt)); do
        if eval "$ready" || ! kill -0 "$switch_pid" 2>/dev/null; then
            break
        fi
        sleep 0.05
    done
    if ! eval "$ready"; then
        cat "$work/switch.log" >&2
        exit 1
    fi
}

if [[ $backend == xdp ]]; then
    ifindex() { ip -o link show dev "$1" | cut -d: -f1; }
    clang -target bpf -O2 -g -Wall -Wextra -I"/usr/include/$(cc -dumpmachine)" \
        -DV6_IFINDEX="$(ifindex s6)" -DV4_IFINDEX="$(ifindex s4)" \
        -c nat64.bpf.c -o "$work/nat64.o"
    for port in s6 s4; do
        ip link set dev "$port" xdpgeneric obj "$work/nat64.o" sec xdp
    done
elif [[ $backend == p4 ]]; then
    simple_switch --notifications-addr "ipc://$work/notifications" \
        -i 1@s6 -i 2@s4 "$work/nat64.json" >"$work/switch.log" 2>&1 &
    switch_pid=$!
    trap 'kill "$switch_pid" 2>/dev/null || true; wait "$switch_pid" 2>/dev/null || true' EXIT
    wait_for '[[ -n $(ss -Hltn "sport = :9090") ]]'
else
    ./nat64-dpdk -l 0 --no-pci --no-huge --no-shconf --no-telemetry \
        --vdev 'net_pcap0,rx_iface_in=s6,tx_iface=s6' \
        --vdev 'net_pcap1,rx_iface_in=s4,tx_iface=s4' >"$work/switch.log" 2>&1 &
    switch_pid=$!
    trap 'kill "$switch_pid" 2>/dev/null || true; wait "$switch_pid" 2>/dev/null || true' EXIT
    wait_for 'grep -q "^DPDK NAT64 ready$" "$work/switch.log"'
fi

python3 check.py
LAB

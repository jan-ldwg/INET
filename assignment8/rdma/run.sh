#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

make

address=10.69.0.1
netdev=npa9-rxe
peer=npa9-rxe-peer
rdma_device=npa9_rxe
server_log=$(mktemp)
server_pid=
link_created=0
rdma_created=0

cleanup() {
    local status=$?
    if [[ -n $server_pid ]]; then
        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi
    if ((rdma_created)); then
        sudo npa-rdma down "$rdma_device" || status=1
    fi
    if ((link_created)); then
        sudo ip link delete "$netdev" || status=1
    fi
    rm -f -- "$server_log" || status=1
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

sudo ip link add "$netdev" type veth peer name "$peer"
link_created=1
sudo ip address add "$address/24" dev "$netdev"
sudo ip link set "$netdev" up
sudo ip link set "$peer" up
sudo npa-rdma up rxe "$netdev" "$rdma_device"
rdma_created=1

timeout 15s ./server "$address" >"$server_log" 2>&1 &
server_pid=$!
for ((attempt = 0; attempt < 100; ++attempt)); do
    if grep -q '^Server listening on ' "$server_log" || ! kill -0 "$server_pid" 2>/dev/null; then
        break
    fi
    sleep 0.05
done
if ! grep -q '^Server listening on ' "$server_log"; then
    cat "$server_log" >&2
    echo "RDMA server did not start" >&2
    exit 1
fi

client_status=0
server_status=0
timeout 12s ./client "$address" || client_status=$?
wait "$server_pid" || server_status=$?
server_pid=
cat "$server_log"

if ((client_status != 0 || server_status != 0)); then
    echo "RDMA exchange failed (client=$client_status, server=$server_status)" >&2
    exit 1
fi

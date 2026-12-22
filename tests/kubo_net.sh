#!/bin/sh
# Network interop with Kubo in Docker; not part of make test.
# 1. fetch: cidforge fetch reads files Kubo added, block by block, from
#    Kubo's gateway (GET /ipfs/CID?format=raw); cat must give the input.
# 2. serve: inside Kubo's container, busybox wget reads every block of each
#    file from cidforge serve, ipfs block put must derive the same CID, and
#    ipfs cat must give the input. curl checks the headers on the host.
# The container is removed on exit; the image is left to the caller.
# Usage: sh tests/kubo_net.sh   (run make cidforge tests/gen first; needs curl)
set -eu

KUBO=${KUBO:-ipfs/kubo:v0.43.2}
name=cidforge-kubo-net-$$
work=$(mktemp -d "${TMPDIR:-/tmp}/cidforge-net.XXXXXX")
spid=
cleanup() {
    if [ -n "$spid" ]; then
        kill "$spid" 2>/dev/null || true
        wait "$spid" 2>/dev/null || true
    fi
    docker rm -f "$name" >/dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT

# seed size: 0 bytes to 50 MB, one and two levels.
cat >"$work/cases" <<'EOF'
1 0
1 1
1 262144
1 262145
5 3145729
2 50000000
EOF
n=0
while read -r seed size; do
    n=$((n + 1))
    tests/gen "$seed" "$size" >"$work/in$n"
done <"$work/cases"

docker run -d --name "$name" -p 127.0.0.1::8080 --entrypoint sh "$KUBO" -c '
    ipfs init -e >/dev/null 2>&1
    ipfs config Addresses.Gateway /ip4/0.0.0.0/tcp/8080
    exec ipfs daemon --offline' >/dev/null
port=$(docker port "$name" 8080/tcp | sed -n 's/^127\.0\.0\.1:\([0-9]*\)$/\1/p')
i=0
until docker logs "$name" 2>&1 | grep -q 'Daemon is ready'; do
    i=$((i + 1))
    [ "$i" -lt 100 ] || { docker logs "$name"; exit 1; }
    sleep 0.2
done
docker exec "$name" ipfs version --all | head -1
tar -C "$work" -cf - cases $(cd "$work" && ls in*) |
    docker exec -i "$name" sh -c 'mkdir -p /w && tar -x -C /w'

echo "1. cidforge fetch from Kubo's gateway at 127.0.0.1:$port"
n=0
while read -r seed size; do
    n=$((n + 1))
    cid=$(docker exec "$name" ipfs add -Q --cid-version=1 "/w/in$n")
    ours=$(./cidforge --store "$work/ours" add "$work/in$n")
    [ "$cid" = "$ours" ] || { echo "kubo $cid, cidforge $ours"; exit 1; }
    ./cidforge --store "$work/fetched" fetch --peer "127.0.0.1:$port" "$cid" \
        2>"$work/err" || { cat "$work/err"; exit 1; }
    ./cidforge --store "$work/fetched" cat "$cid" | cmp - "$work/in$n"
    echo "  size=$size $cid: $(sed 's/^cidforge: fetch: //' "$work/err"), cat identical"
    echo "$n $cid" >>"$work/roots"
done <"$work/cases"
echo "  Kubo's raw block response head:"
curl -sS -D - -o /dev/null -H 'Accept: application/vnd.ipld.raw' \
    "http://127.0.0.1:$port/ipfs/$cid?format=raw" | sed 's/^/    /'

# The container reaches the host as host.docker.internal (Docker Desktop);
# elsewhere set HOST_FROM_CONTAINER to an address of the host it can reach
# and SERVE_LISTEN to match.
listen=${SERVE_LISTEN:-127.0.0.1:0}
./cidforge --store "$work/ours" serve --listen "$listen" 2>"$work/serve.err" &
spid=$!
i=0
until sport=$(sed -n 's/.*listening on .*:\([0-9][0-9]*\)$/\1/p' "$work/serve.err") &&
    [ -n "$sport" ]; do
    i=$((i + 1))
    [ "$i" -lt 100 ] || { cat "$work/serve.err"; exit 1; }
    sleep 0.1
done
host=${HOST_FROM_CONTAINER:-host.docker.internal}
echo "2. Kubo's container reads blocks from cidforge serve at $host:$sport"
docker exec -i "$name" sh -c '
    set -eu
    export IPFS_PATH=/tmp/fresh
    ipfs init -e >/dev/null 2>&1
    while read -r n root; do
        # Every block of the file, as Kubo lists them in its own repo.
        count=0
        for c in $root $(IPFS_PATH=/data/ipfs ipfs refs -r -u "$root"); do
            wget -q -O /tmp/b "http://'"$host:$sport"'/ipfs/$c?format=raw"
            case $c in bafk*) codec=raw ;; *) codec=dag-pb ;; esac
            got=$(ipfs block put --offline --cid-codec=$codec --mhtype=sha2-256 </tmp/b)
            [ "$got" = "$c" ] || { echo "block $c became $got"; exit 1; }
            count=$((count + 1))
        done
        ipfs cat --offline "$root" | cmp - "/w/in$n"
        echo "  $root: $count blocks put into a fresh repo, ipfs cat identical"
    done' <"$work/roots"

echo "3. curl against cidforge serve"
u=http://127.0.0.1:$sport/ipfs/$cid
curl -sS -D "$work/h" -o "$work/body" "$u?format=raw"
./cidforge --store "$work/ours" block get "$cid" | cmp - "$work/body"
sed 's/^/    /' "$work/h"
for h in 'content-type: application/vnd.ipld.raw' \
    'x-content-type-options: nosniff' \
    'cache-control: public, max-age=29030400, immutable' \
    "etag: \"$cid.raw\""; do
    tr -d '\r' <"$work/h" | grep -qix "$h" || { echo "missing: $h"; exit 1; }
done
echo "  bytes and headers as expected"

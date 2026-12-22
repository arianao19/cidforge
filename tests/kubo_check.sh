#!/bin/sh
# Compatibility check against Kubo in Docker; not part of make test.
# Forward: prints the root CID `ipfs add --cid-version=1` gives for each test
# input (the vectors in test_import.c) and compares it with cidforge add.
# Reverse: every block cidforge wrote goes into an empty Kubo repo with
# `ipfs block put`; the CIDs must match and `ipfs cat` must give the input.
# Usage: sh tests/kubo_check.sh   (run make cidforge tests/gen first)
set -eu

KUBO=${KUBO:-ipfs/kubo:v0.43.2}
work=$(mktemp -d "${TMPDIR:-/tmp}/cidforge-kubo.XXXXXX")
cleanup() {
    rm -rf "$work"
}
trap cleanup EXIT

# seed size chunk max-links: the same table as test_import.c.
cat >"$work/cases" <<'EOF'
1 0 262144 174
1 1 262144 174
1 262144 262144 174
1 262145 262144 174
1 45613056 262144 174
1 45613057 262144 174
2 50000000 262144 174
3 30276 1 174
3 30277 1 174
4 10 1 3
4 28 1 3
5 3145729 1048576 174
EOF

n=0
while read -r seed size chunk links; do
    n=$((n + 1))
    tests/gen "$seed" "$size" >"$work/in$n"
done <"$work/cases"

cat >"$work/run.sh" <<'EOF'
set -eu
ipfs init -e >/dev/null 2>&1
n=0
while read -r seed size chunk links; do
    n=$((n + 1))
    cid=$(ipfs add -Q --offline --cid-version=1 --chunker="size-$chunk" \
        --max-file-links="$links" "/w/in$n")
    echo "kubo $seed $size $chunk $links $cid"
done </w/cases

# Reverse: a fresh repo that holds none of these blocks.
export IPFS_PATH=/tmp/reverse
ipfs init -e >/dev/null 2>&1
for f in /w/store/blocks/*/*; do
    name=${f##*/}
    case $name in
    bafk*) codec=raw ;;
    bafy*) codec=dag-pb ;;
    *) echo "unexpected block name $name"; exit 1 ;;
    esac
    got=$(ipfs block put --offline --cid-codec="$codec" --mhtype=sha2-256 <"$f")
    if [ "$got" != "$name" ]; then
        echo "block put: $name became $got"
        exit 1
    fi
done
while read -r n root; do
    ipfs cat --offline "$root" >/tmp/out
    cmp /tmp/out "/w/in$n"
    rm /tmp/out
done </w/roots
echo "reverse: $(ls /w/store/blocks/*/* | wc -l) blocks put, $(wc -l </w/roots) files cat identical"
EOF

# cidforge's side of the reverse check: the cases with Kubo's defaults.
n=0
while read -r seed size chunk links; do
    n=$((n + 1))
    if [ "$links" = 174 ]; then
        root=$(./cidforge --store "$work/store" add --chunk-size "$chunk" "$work/in$n")
        echo "$n $root" >>"$work/roots"
    fi
done <"$work/cases"

# No bind mount: the inputs go in, and the results come out, through pipes.
tar -C "$work" -cf - . |
    docker run -i --rm --entrypoint sh "$KUBO" -c \
        'mkdir /w && tar -x -C /w && sh /w/run.sh' >"$work/out"
docker run --rm --entrypoint ipfs "$KUBO" version --all | head -1
grep -v '^kubo ' "$work/out"
sed -n 's/^kubo //p' "$work/out" >"$work/kubo"

# CIDv0 read: Kubo's default import (CIDv0, dag-pb leaves, two levels) of
# input 6, read back by cidforge from the blocks alone.
tar -C "$work" -cf - in6 |
    docker run -i --rm --entrypoint sh "$KUBO" -c '
        set -e
        mkdir -p /w/v0 && tar -x -C /w && ipfs init -e >/dev/null 2>&1
        root=$(ipfs add -Q --offline /w/in6)
        echo "$root" >/w/v0/root
        for c in $root $(ipfs refs -r -u --offline "$root"); do
            ipfs block get --offline "$c" >"/w/v0/$c"
        done
        tar -C /w/v0 -cf - .' >"$work/v0.tar"
mkdir "$work/v0"
tar -x -C "$work/v0" -f "$work/v0.tar"
v0=$(cat "$work/v0/root")
for f in "$work"/v0/Qm*; do
    ./cidforge --store "$work/v0store" block put --codec dag-pb "$f" >/dev/null
done
./cidforge --store "$work/v0store" cat "$v0" | cmp - "$work/in6"
echo "cidv0: $v0: $(ls "$work"/v0/Qm* | wc -l) blocks from Kubo, cidforge cat identical"

# Forward: Kubo's CIDs against cidforge's for the same cases.
fail=0
n=0
while read -r seed size chunk links cid; do
    n=$((n + 1))
    if [ "$links" = 174 ]; then
        ours=$(sed -n "/^$n /s/^$n //p" "$work/roots")
    else
        ours="(max-links $links: see test_import)"
    fi
    echo "seed=$seed size=$size chunk=$chunk links=$links kubo=$cid cidforge=$ours"
    if [ "$links" = 174 ] && [ "$ours" != "$cid" ]; then
        fail=1
    fi
done <"$work/kubo"
exit $fail

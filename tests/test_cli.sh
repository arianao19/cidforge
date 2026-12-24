#!/bin/sh
# The cidforge command line against a real store. Expected CIDs are Kubo's
# (see test_import.c). Run by make test, from the top directory.
set -eu

work=$(mktemp -d "${TMPDIR:-/tmp}/cidforge-cli.XXXXXX")
pids=
cleanup() {
    status=$?
    # A failed grep, cmp or test says nothing itself.
    if test "$status" -ne 0; then
        echo "test_cli.sh: failed; the last command's stderr:" >&2
        cat "$work/err" >&2 || true
    fi
    for pid in $pids; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    chmod -R u+w "$work" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT
store=$work/store
cf() {
    ./cidforge --store "$store" "$@"
}

windows=false
case "$(uname -s)" in
MINGW* | MSYS* | UCRT* | CLANG*) windows=true ;;
esac

# rc CODE CMD...: CMD must exit with CODE; its output goes to $work/out and
# $work/err.
rc() {
    want=$1
    shift
    set +e
    "$@" >"$work/out" 2>"$work/err"
    got=$?
    set -e
    if test "$got" -ne "$want"; then
        echo "expected exit $want, got $got: $*" >&2
        cat "$work/err" >&2
        exit 1
    fi
}

# block_file CID [STORE]: the file of a block in the store.
block_file() {
    shard=$(printf '%s' "$1" | tail -c 3 | head -c 2)
    echo "${2:-$store}/blocks/$shard/$1"
}

empty=bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku
one=bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774
leaf=bafkreiguxnxxlhspokdwjxhsn2enlnng7g6vnbh33sbx7f5qkm2jqpu2ly
two=bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq
big=bafybeicnwesctnkqagfdnci2ynlpplbuv3ksgpqshbysnrv2xzgpji77dy
tests/gen 1 0 >"$work/empty"
tests/gen 1 1 >"$work/one"
tests/gen 1 262144 >"$work/leaf"
tests/gen 1 262145 >"$work/two"
tests/gen 5 3145729 >"$work/big"

# Usage errors: 2.
rc 2 ./cidforge
rc 2 env CIDFORGE_STORE= ./cidforge cat "$empty"
rc 2 cf frobnicate
rc 2 cf add
rc 2 cf add --chunk-size 0 "$work/one"
rc 2 cf add --chunk-size 1048577 "$work/one"
rc 2 cf add --chunk-size 12x "$work/one"
rc 2 cf block put --codec cbor "$work/one"
rc 2 cf block frob
./cidforge --help | grep -q '^usage: cidforge'
./cidforge --version | grep -q '^cidforge [0-9]'
# Reading needs a store; writing makes one.
rc 1 cf cat "$empty"
grep -q 'no store at' "$work/err"
# Input that cannot be read, or is refused, makes none.
printf 'not dag-pb' >"$work/junk"
for input in "$work/no-such-file" "$work"; do
    rc 1 cf add "$input"
    rc 1 cf block put "$input"
done
rc 3 cf block put --codec dag-pb "$work/junk"
if test -e "$store"; then
    echo "a store was made for input that failed" >&2
    exit 1
fi

# add prints Kubo's CIDs; from a file and from stdin alike.
test "$(cf add "$work/empty")" = "$empty"
test "$(cf add "$work/one")" = "$one"
test "$(cf add "$work/leaf")" = "$leaf"
test "$(cf add "$work/two")" = "$two"
test "$(cf add - <"$work/two")" = "$two"
test "$(cf add --chunk-size 1048576 "$work/big")" = "$big"
test "$(CIDFORGE_STORE=$store ./cidforge add "$work/one")" = "$one"
rc 2 cf cat bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvykv
rc 4 cf cat bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha
rc 1 cf add "$work/no-such-file"
rc 1 cf add "$work"

# cat gives the bytes back.
for f in empty one leaf two big; do
    eval "cid=\$$f"
    cf cat "$cid" | cmp - "$work/$f"
done

# A store as the first version wrote it. Never change these bytes: every
# later version must read them, and give the same input the same CID.
v1=$work/v1
v1cid=bafybeif6p7o3rjqvudy75ck7dzmdfrjolu72xw6s5453neu7cvjjem4e5e
mkdir -p "$v1/blocks/e5" "$v1/blocks/uz" "$v1/blocks/w7"
printf 'cidforge store 1\n' >"$v1/VERSION"
printf 'cidfo' \
    >"$v1/blocks/uz/bafkreidjmlejw3xe5iqnihfmr6shxvj5qeeyaisxk5ydp3kuaekgpgouzy"
printf 'rge\n' \
    >"$v1/blocks/w7/bafkreibmcsac76mp54d73pifkmvllosnpkzyqrwnjaewpvcjqcxt2kyw7u"
{
    printf '\022\052\012\044\001\125\022\040\151\142\310\233\156\344\352\040'
    printf '\324\034\254\217\244\173\325\075\201\011\200\042\127\127\160\067'
    printf '\355\124\001\024\147\231\324\316\022\000\030\005\022\052\012\044'
    printf '\001\125\022\040\054\024\200\057\371\217\357\007\375\275\005\123'
    printf '\052\265\272\115\172\263\210\106\315\110\011\147\324\111\200\257'
    printf '\075\053\026\375\022\000\030\004\012\010\010\002\030\011\040\005'
    printf '\040\004'
} >"$v1/blocks/e5/$v1cid"
test "$(./cidforge --store "$v1" cat "$v1cid")" = cidforge
rc 0 ./cidforge --store "$v1" verify
grep -q ' 3 blocks, all intact' "$work/err"
test "$(printf 'cidforge\n' |
    ./cidforge --store "$v1" add --chunk-size 5 -)" = "$v1cid"

# block get and put: the same bytes and CID both ways.
cf block get "$two" >"$work/node"
test "$(cf block put --codec dag-pb "$work/node")" = "$two"
test "$(cf block put - <"$work/node")" = "$(cf block put --codec raw "$work/node")"
cf block get "$leaf" | cmp - "$work/leaf"
rc 3 cf block put --codec dag-pb "$work/junk"
rc 4 cf block get bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha
tests/gen 9 2097153 >"$work/huge"
rc 1 cf block put "$work/huge"
grep -q 'over a size limit' "$work/err"

# CIDv0 for reading: a Kubo CIDv0 leaf (ipfs add of gen 1 3) put as a block.
printf '\012\011\010\002\022\003\135\153\264\030\003' >"$work/v0"
test "$(cf block put --codec dag-pb "$work/v0")" = \
    bafybeidogvmwx3p55qmdfjfh4aidkt75p3agxh446mye5nxspujyygdgoe
tests/gen 1 3 >"$work/three"
cf cat QmVkrjoC6GKcyTTjtnVsCshp8VF9KHHzW71RtwVD2E3sxt | cmp - "$work/three"
# A directory is not a file.
printf '\012\002\010\001' >"$work/dir"
cf block put --codec dag-pb "$work/dir" >/dev/null
rc 1 cf cat QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3Nn
grep -q 'not a UnixFS file' "$work/err"

rc 0 cf verify
grep -q 'all intact' "$work/err"
rc 0 cf verify "$two"
grep -q '3 blocks read, 0 bad' "$work/err"

# One flipped byte in a leaf: cat fails and names it, verify names it.
file=$(block_file "$leaf")
cp "$file" "$work/saved"
chmod u+w "$file"
printf 'X' | dd of="$file" bs=1 seek=1000 conv=notrunc 2>/dev/null
rc 3 cf cat "$two"
grep -q "$leaf: block does not match its CID" "$work/err"
test ! -s "$work/out" # the bad leaf comes first: nothing was written
rc 3 cf cat "$leaf"
rc 3 cf block get "$leaf"
rc 3 cf verify
grep -q "^$leaf: block does not match its CID" "$work/out"
test "$(wc -l <"$work/out")" -eq 1
rc 3 cf verify "$two"
grep -q "^$leaf:" "$work/out"
# The second leaf still reads: report mode goes on past the bad one.
grep -q '2 blocks read, 1 bad' "$work/err"
# Putting the good bytes repairs it.
test "$(cf block put "$work/leaf")" = "$leaf"
cf cat "$two" | cmp - "$work/two"

# Truncated: the same.
chmod u+w "$file"
head -c 100 "$work/saved" >"$file"
rc 3 cf cat "$two"
grep -q "$leaf" "$work/err"
test "$(cf add "$work/two")" = "$two" # add repairs too
cf cat "$two" | cmp - "$work/two"

# Missing: 4, from cat and from verify of the DAG.
rm "$file"
rc 4 cf cat "$two"
rc 4 cf verify "$two"
grep -q "^$leaf: block not in the store" "$work/out"
rc 0 cf verify # the store itself is fine
cf add "$work/leaf" >/dev/null

# A crash between write and rename leaves a temp file: ignored, then swept.
printf 'half a block' >"$store/tmp/99999.0"
cf cat "$two" | cmp - "$work/two"
rc 0 cf verify
grep -q '1 left by crashes removed' "$work/err"
test ! -e "$store/tmp/99999.0"

# Something that is not a block.
printf 'x' >"$store/blocks/stray"
rc 3 cf verify
grep -q '^blocks/stray: ' "$work/out"
rm "$store/blocks/stray"
if ! $windows; then # no control bytes in names there
    stray=$(printf 'a\033[2Jb\nc')
    printf 'x' >"$store/blocks/$stray"
    rc 3 cf verify
    grep -q '^blocks/a?\[2Jb?c: ' "$work/out"
    rm "$store/blocks/$stray"
fi

# A read-only store still reads and verifies; adding new data fails.
if $windows; then
    echo "test_cli.sh: read-only store skipped on Windows"
elif [ "$(id -u)" = 0 ]; then
    echo "test_cli.sh: read-only store skipped as root"
else
    printf 'left' >"$store/tmp/99999.1"
    chmod -R a-w "$store"
    cf cat "$big" | cmp - "$work/big"
    rc 0 cf verify
    grep -q '0 left by crashes removed, 1 kept' "$work/err"
    test "$(cf add "$work/one")" = "$one" # present: nothing to write
    printf 'new' >"$work/new"
    rc 1 cf add "$work/new"
    grep -qi 'permission denied' "$work/err"
    chmod -R u+w "$store"
fi

# A later read error must not hide bad data found before it: three 1-byte
# leaves, the first damaged, the second unreadable.
if ! $windows && [ "$(id -u)" != 0 ]; then
    printf 'abc' >"$work/abc"
    abc=$(cf add --chunk-size 1 "$work/abc")
    a=$(printf a | cf block put -)
    b=$(printf b | cf block put -)
    printf 'X' >"$(block_file "$a")"
    chmod 0 "$(block_file "$b")"
    rc 3 cf verify "$abc"
    grep -q "^$a: block does not match its CID" "$work/out"
    chmod 0644 "$(block_file "$b")"
    printf a | cf block put - >/dev/null
fi

# Output that cannot be written is an error (Linux has /dev/full). MSYS2's
# /dev/full exists only inside its shell; a native program sees a plain file.
if ! $windows && [ -w /dev/full ]; then
    rc 1 sh -c "./cidforge --help >/dev/full"
    rc 1 sh -c "./cidforge --store '$store' add '$work/one' >/dev/full"
    rc 1 sh -c "./cidforge --store '$store' block put '$work/one' >/dev/full"
    rc 1 sh -c "./cidforge --store '$store' cat '$two' >/dev/full"
    printf 'x' >"$store/blocks/stray"
    rc 3 sh -c "./cidforge --store '$store' verify >/dev/full"
    rm "$store/blocks/stray"
else
    echo "test_cli.sh: no /dev/full: output error checks skipped"
fi

# serve and fetch over loopback.
# start NAME CMD...: CMD in the background, stderr in $work/NAME.err; sets
# port to the one it listens on (it asks for port 0).
start() {
    name=$1
    shift
    : >"$work/$name.err" # the loop may read it before CMD's shell opens it
    "$@" 2>"$work/$name.err" &
    pids="$pids $!"
    i=0
    port=
    while test -z "$port"; do
        port=$(sed -n 's/.*listening on 127\.0\.0\.1:\([0-9][0-9]*\).*/\1/p' \
            "$work/$name.err")
        i=$((i + 1))
        if test "$i" -gt 100; then
            echo "$name did not start" >&2
            cat "$work/$name.err" >&2
            exit 1
        fi
        test -n "$port" || sleep 0.1
    done
}
fetched=$work/fetched
get() {
    ./cidforge --store "$fetched" fetch "$@"
}

rc 2 cf serve --listen nowhere
rc 2 cf serve --listen 127.0.0.1:65536
rc 2 cf serve --listen ::1:80
rc 2 cf fetch "$two"
rc 2 cf fetch --peer nowhere "$two"
rc 2 cf fetch --peer 127.0.0.1:1 --timeout 0 "$two"
rc 2 cf fetch --peer 127.0.0.1:1 not-a-cid
rc 1 ./cidforge --store "$work/no-store" serve --listen 127.0.0.1:0
grep -q 'no store at' "$work/err"

tests/gen 2 50000000 >"$work/fifty"
fifty=bafybeigsmk7xvouicp7p552d53lbv43azvj4oazewc4rhy6mtgma7vhxka
test "$(cf add "$work/fifty")" = "$fifty"
start serve ./cidforge --store "$store" serve --listen 127.0.0.1:0
honest=127.0.0.1:$port
rc 1 cf serve --listen "$honest" # the port is taken

# Every file, from 0 bytes to a 50 MB DAG of two levels, byte for byte.
for f in empty one leaf two big fifty; do
    eval "cid=\$$f"
    rc 0 get --peer "$honest" "$cid"
    get --peer "$honest" "$cid" 2>"$work/err" # all present: nothing fetched
    grep -q ' 0 fetched' "$work/err"
    ./cidforge --store "$fetched" cat "$cid" | cmp - "$work/$f"
done
grep -q '^cidforge: fetch: 194 blocks, 0 fetched' "$work/err"
# A CIDv0 root, and a block the server does not have.
rc 0 get --peer "$honest" QmVkrjoC6GKcyTTjtnVsCshp8VF9KHHzW71RtwVD2E3sxt
rc 4 get --peer "$honest" bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha
grep -q "$honest: .*: 404 Not Found" "$work/err"
# Resume: only what is missing or damaged is fetched again.
rm "$(block_file "$leaf" "$fetched")"
printf 'X' >"$(block_file "$one" "$fetched")"
rc 0 get --peer "$honest" "$two"
grep -q ' 1 fetched (262144 bytes)' "$work/err"
rc 0 get --peer "$honest" "$one"
grep -q ' 1 fetched (1 bytes)' "$work/err"
rc 0 ./cidforge --store "$fetched" verify
# A peer that is down is skipped.
rm -rf "$fetched"
rc 0 get --timeout 5 --peer 127.0.0.1:1 --peer "$honest" "$two"
grep -q '127.0.0.1:1: .*: connect: ' "$work/err"

# Peers that lie, each before an honest one, then alone.
start lie_wrong tests/test_peer wrong
wrong=$port
start lie_type tests/test_peer type
type=$port
start lie_big tests/test_peer big
big_peer=$port
start lie_length tests/test_peer length
length=$port
start lie_chunked tests/test_peer chunked
chunked=$port
start lie_drop tests/test_peer drop
drop=$port
start lie_slow tests/test_peer slow
slow=$port
start lie_missing tests/test_peer missing
missing=$port
liar() {
    mode=$1 alone=$2 why=$3
    eval "liar_port=\$$mode"
    rm -rf "$fetched"
    rc 0 get --timeout 1 --peer "127.0.0.1:$liar_port" --peer "$honest" "$two"
    grep -q "127.0.0.1:$liar_port: .*: $why" "$work/err"
    ./cidforge --store "$fetched" cat "$two" | cmp - "$work/two"
    rm -rf "$fetched"
    rc "$alone" get --timeout 1 --peer "127.0.0.1:$liar_port" "$two"
    test ! -e "$(block_file "$two" "$fetched")"
}
liar wrong 3 'bytes do not hash to the CID'
liar type 1 'Content-Type is not application/vnd.ipld.raw'
liar big_peer 1 'Content-Length 2097153 is over 2097152'
liar length 1 'bad Content-Length'
liar chunked 1 'Transfer-Encoding is not supported'
liar drop 1 'connection closed after 10 of 1000 body bytes'
liar slow 1 'timed out'
liar missing 4 '404 Not Found'
# A liar is asked once; the honest peer serves the rest.
rm -rf "$fetched"
rc 0 get --peer "127.0.0.1:$wrong" --peer "$honest" "$fifty"
test "$(grep -c "127.0.0.1:$wrong" "$work/err")" -eq 1
./cidforge --store "$fetched" cat "$fifty" | cmp - "$work/fifty"

# What curl sees, where there is curl.
if command -v curl >/dev/null 2>&1; then
    u=http://$honest/ipfs
    code() {
        curl -s -o /dev/null -w '%{http_code}' "$@"
    }
    curl -sS -D "$work/h" -o "$work/body" "$u/$leaf?format=raw"
    cmp "$work/body" "$work/leaf"
    for h in 'content-type: application/vnd.ipld.raw' \
        'content-length: 262144' \
        'x-content-type-options: nosniff' \
        'cache-control: public, max-age=29030400, immutable' \
        "etag: \"$leaf.raw\"" \
        "content-disposition: attachment; filename=\"$leaf.bin\"" \
        'vary: accept'; do
        tr -d '\r' <"$work/h" | grep -qix "$h"
    done
    test "$(code -H 'Accept: application/vnd.ipld.raw' "$u/$leaf")" = 200
    test "$(code -I "$u/$leaf?format=raw")" = 200
    curl -sS -I -o /dev/null -D "$work/h" "$u/$leaf?format=raw"
    tr -d '\r' <"$work/h" | grep -qix 'content-length: 262144'
    test "$(code -H "If-None-Match: \"$leaf.raw\"" "$u/$leaf?format=raw")" = 304
    test "$(code "$u/bafkqaaa?format=raw")" = 200
    test "$(code "$u/bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha?format=raw")" = 404
    test "$(code -H 'Cache-Control: only-if-cached' "$u/bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha?format=raw")" = 412
    test "$(code "$u/$leaf")" = 406
    test "$(code "$u/$leaf?format=car")" = 400
    test "$(code "$u/nonsense?format=raw")" = 400
    test "$(code "$u/$two/x?format=raw")" = 400
    test "$(code "http://$honest/")" = 404
    test "$(code -X POST "$u/$leaf?format=raw")" = 405
    test "$(code -H "X-Big: $(head -c 9000 "$work/big" | od -An -tx1 | tr -d ' \n' | head -c 9000)" "$u/$leaf?format=raw")" = 431
else
    echo "test_cli.sh: no curl: HTTP header checks skipped"
fi

echo "test_cli.sh: ok"

#!/bin/sh
# The cidforge command line against a real store. Expected CIDs are Kubo's
# (see test_import.c). Run by make test, from the source directory.
set -eu

work=$(mktemp -d "${TMPDIR:-/tmp}/cidforge-cli.XXXXXX")
cleanup() {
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

# The file of a block in the store.
block_file() {
    shard=$(printf '%s' "$1" | tail -c 3 | head -c 2)
    echo "$store/blocks/$shard/$1"
}

empty=bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku
one=bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774
leaf=bafkreiguxnxxlhspokdwjxhsn2enlnng7g6vnbh33sbx7f5qkm2jqpu2ly
two=bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq
big=bafybeicnwesctnkqagfdnci2ynlpplbuv3ksgpqshbysnrv2xzgpji77dy
./gen 1 0 >"$work/empty"
./gen 1 1 >"$work/one"
./gen 1 262144 >"$work/leaf"
./gen 1 262145 >"$work/two"
./gen 5 3145729 >"$work/big"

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
# Reading needs a store; writing makes one.
rc 1 cf cat "$empty"
grep -q 'no store at' "$work/err"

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

# block get and put: the same bytes and CID both ways.
cf block get "$two" >"$work/node"
test "$(cf block put --codec dag-pb "$work/node")" = "$two"
test "$(cf block put - <"$work/node")" = "$(cf block put --codec raw "$work/node")"
cf block get "$leaf" | cmp - "$work/leaf"
printf 'not dag-pb' >"$work/junk"
rc 3 cf block put --codec dag-pb "$work/junk"
rc 4 cf block get bafkreidwyr2qhgawv3feo3jpzc7ryriknqkjfmvegclzrc6lgbi6c5dtha
./gen 9 2097153 >"$work/huge"
rc 1 cf block put "$work/huge"
grep -q 'over a size limit' "$work/err"

# CIDv0 for reading: a Kubo CIDv0 leaf (ipfs add of gen 1 3) put as a block.
printf '\012\011\010\002\022\003\135\153\264\030\003' >"$work/v0"
test "$(cf block put --codec dag-pb "$work/v0")" = \
    bafybeidogvmwx3p55qmdfjfh4aidkt75p3agxh446mye5nxspujyygdgoe
./gen 1 3 >"$work/three"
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
    rc 1 sh -c "./cidforge --store '$store' add '$work/one' >/dev/full"
    rc 1 sh -c "./cidforge --store '$store' block put '$work/one' >/dev/full"
    rc 1 sh -c "./cidforge --store '$store' cat '$two' >/dev/full"
    printf 'x' >"$store/blocks/stray"
    rc 3 sh -c "./cidforge --store '$store' verify >/dev/full"
    rm "$store/blocks/stray"
else
    echo "test_cli.sh: no /dev/full: output error checks skipped"
fi

echo "test_cli.sh: ok"

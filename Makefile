CC ?= cc
# -Werror opt-in (make WERROR=-Werror): new compilers add warnings.
WERROR ?=
STD ?= -std=c11
# Windows (mingw-w64): -static so cidforge.exe needs no DLL beyond the
# system ones. BSD make expands the nested name too.
LDLIBS_Windows_NT = -static -lws2_32
LDLIBS ?= $(LDLIBS_$(OS))
CFLAGS = -O2 $(STD) -Wall -Wextra -Wpedantic $(WERROR) -D_FILE_OFFSET_BITS=64 $(CPPFLAGS)

# test_net includes net.c itself.
SRC_BASE = cid.c sha256.c dagpb.c import.c store.c dag.c http.c os_win.c
SRC = $(SRC_BASE) net.c
HDR = cid.h sha256.h dagpb.h import.h store.h dag.h http.h net.h os.h
TESTS = test_cid test_dagpb test_import test_depth test_store test_fuzz test_http test_net

# fuzz/fuzz_NAME.c with seeds in fuzz/corpus/NAME. fuzz_dag brings its own
# cf_store_get and includes dag.c, so no harness links store.c.
FUZZ = varint multihash cid_bin cid_text dagpb unixfs http_request http_response dag
FUZZ_SRC = cid.c sha256.c dagpb.c http.c
FUZZ_CC = clang
FUZZ_FLAGS = -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all
FUZZ_TIME = 60

cidforge: cidforge.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ cidforge.c $(SRC) $(LDLIBS)

# A peer that lies, for test_cli.sh.
test_peer: test_peer.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_peer.c $(SRC) $(LDLIBS)

gen: gen.c testgen.h
	$(CC) $(CFLAGS) -o $@ gen.c $(LDLIBS)

test_cid: test_cid.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_cid.c $(SRC) $(LDLIBS)

test_dagpb: test_dagpb.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_dagpb.c $(SRC) $(LDLIBS)

test_import: test_import.c testgen.h $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_import.c $(SRC) $(LDLIBS)

# A small depth limit, so the import's check of it runs in a few bytes.
test_depth: test_depth.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -DCF_DEPTH_MAX=3 -o $@ test_depth.c $(SRC) $(LDLIBS)

test_store: test_store.c testdir.h $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_store.c $(SRC) $(LDLIBS)

test_fuzz: test_fuzz.c testdir.h $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_fuzz.c $(SRC) $(LDLIBS)

test_http: test_http.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_http.c $(SRC) $(LDLIBS)

test_net: test_net.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_net.c $(SRC_BASE) $(LDLIBS)

.PHONY: test clean fuzz fuzz-run fuzz-replay
test: cidforge gen test_peer $(TESTS) fuzz-replay
	./test_cid
	./test_dagpb
	./test_import
	./test_depth
	./test_store
	./test_fuzz
	./test_http
	./test_net
	sh ./test_cli.sh

# Each harness as a plain program that replays its corpus: any compiler.
fuzz-replay: $(FUZZ_SRC) dag.c $(HDR) fuzz/fuzz.h fuzz/standalone.c
	for h in $(FUZZ); do \
		$(CC) $(CFLAGS) -o fuzz/replay_$$h fuzz/standalone.c fuzz/fuzz_$$h.c $(FUZZ_SRC) $(LDLIBS) && \
		./fuzz/replay_$$h fuzz/corpus/$$h/* || exit 1; \
	done

# libFuzzer builds; fuzz-run runs each for FUZZ_TIME seconds on a copy of
# its corpus, leaving any crash as fuzz/crash-NAME-*.
fuzz: $(FUZZ_SRC) dag.c $(HDR) fuzz/fuzz.h
	for h in $(FUZZ); do \
		$(FUZZ_CC) $(FUZZ_FLAGS) -o fuzz/fuzz_$$h fuzz/fuzz_$$h.c $(FUZZ_SRC) || exit 1; \
	done

fuzz-run: fuzz
	for h in $(FUZZ); do \
		rm -rf fuzz/work/$$h && mkdir -p fuzz/work/$$h && \
		./fuzz/fuzz_$$h -max_total_time=$(FUZZ_TIME) -max_len=10000 -print_final_stats=1 \
			-artifact_prefix=fuzz/crash-$$h- fuzz/work/$$h fuzz/corpus/$$h || exit 1; \
	done

clean:
	rm -f cidforge gen test_peer $(TESTS)
	rm -f *.exe fuzz/*.exe
	rm -rf *.dSYM fuzz/work fuzz/*.dSYM
	for h in $(FUZZ); do rm -f fuzz/fuzz_$$h fuzz/replay_$$h; done

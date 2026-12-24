CC ?= cc
# -Werror opt-in (make WERROR=-Werror): new compilers add warnings.
WERROR ?=
STD ?= -std=c11
# Windows (mingw-w64): -static so cidforge.exe needs no DLL beyond the
# system ones. BSD make expands the nested name too.
LDLIBS_Windows_NT = -static -lws2_32
LDLIBS ?= $(LDLIBS_$(OS))
CFLAGS = -O2 $(STD) -Wall -Wextra -Wpedantic $(WERROR) -Isrc -D_FILE_OFFSET_BITS=64 $(CPPFLAGS)

OBJ = src/cid.o src/sha256.o src/dagpb.o src/import.o src/fdio.o src/store.o \
	src/dag.o src/http.o src/os_win.o src/net.o
HDR = src/cid.h src/sha256.h src/dagpb.h src/import.h src/fdio.h src/store.h \
	src/dag.h src/http.h src/net.h src/os.h

# Each is tests/NAME.c linked with the library. gen makes test inputs;
# test_peer is a peer that lies, for test_cli.sh.
TESTS = tests/test_cid tests/test_dagpb tests/test_import tests/test_store \
	tests/test_fuzz tests/test_http tests/gen tests/test_peer

# fuzz/fuzz_NAME.c with seeds in fuzz/corpus/NAME. fuzz_dag brings its own
# cf_store_get and includes dag.c, so no harness links store.c.
FUZZ = varint multihash cid_bin cid_text dagpb unixfs http_request http_response dag
FUZZ_SRC = src/cid.c src/sha256.c src/dagpb.c src/http.c
FUZZ_OBJ = $(FUZZ_SRC:.c=.o)
FUZZ_CC = clang
FUZZ_FLAGS = -Isrc -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all
FUZZ_TIME = 60

cidforge: src/cidforge.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ src/cidforge.o $(OBJ) $(LDLIBS)

.SUFFIXES: .c .o
.c.o:
	$(CC) $(CFLAGS) -c -o $@ $<

src/cidforge.o $(OBJ): $(HDR)

$(TESTS): $(TESTS:=.c) tests/testdir.h tests/testgen.h $(OBJ)
	$(CC) $(CFLAGS) -o $@ $@.c $(OBJ) $(LDLIBS)

# A small depth limit, so the import's check of it runs in a few bytes.
# Compiled from source: the objects have the real limit.
tests/test_depth: tests/test_depth.c $(OBJ)
	$(CC) $(CFLAGS) -DCF_DEPTH_MAX=3 -o $@ tests/test_depth.c $(OBJ:.o=.c) $(LDLIBS)

# Includes net.c itself, so links the rest.
tests/test_net: tests/test_net.c $(OBJ)
	$(CC) $(CFLAGS) -o $@ tests/test_net.c $(OBJ:src/net.o=) $(LDLIBS)

# Packagers set DESTDIR; OpenBSD's pages are in $(PREFIX)/man.
PREFIX = /usr/local
MANDIR = $(PREFIX)/share/man
install: cidforge
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1
	install -m 755 cidforge $(DESTDIR)$(PREFIX)/bin/cidforge
	install -m 644 cidforge.1 $(DESTDIR)$(MANDIR)/man1/cidforge.1

.PHONY: install test clean fuzz fuzz-run fuzz-replay
test: cidforge $(TESTS) tests/test_depth tests/test_net fuzz-replay
	./tests/test_cid
	./tests/test_dagpb
	./tests/test_import
	./tests/test_depth
	./tests/test_store
	./tests/test_fuzz
	./tests/test_http
	./tests/test_net
	sh tests/test_cli.sh

# Each harness as a plain program that replays its corpus: any compiler.
fuzz-replay: $(FUZZ_OBJ) src/dag.c $(HDR) fuzz/fuzz.h fuzz/standalone.c
	for h in $(FUZZ); do \
		$(CC) $(CFLAGS) -o fuzz/replay_$$h fuzz/standalone.c fuzz/fuzz_$$h.c $(FUZZ_OBJ) $(LDLIBS) && \
		./fuzz/replay_$$h fuzz/corpus/$$h/* || exit 1; \
	done

# libFuzzer builds; fuzz-run runs each for FUZZ_TIME seconds on a copy of
# its corpus, leaving any crash as fuzz/crash-NAME-*.
fuzz: $(FUZZ_SRC) src/dag.c $(HDR) fuzz/fuzz.h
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
	rm -f cidforge src/*.o $(TESTS) tests/test_depth tests/test_net
	rm -f *.exe tests/*.exe fuzz/*.exe
	rm -rf *.dSYM tests/*.dSYM fuzz/work fuzz/*.dSYM
	for h in $(FUZZ); do rm -f fuzz/fuzz_$$h fuzz/replay_$$h; done

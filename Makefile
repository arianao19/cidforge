CC ?= cc
# -Werror opt-in (make WERROR=-Werror): new compilers add warnings.
WERROR ?=
STD ?= -std=c11
# Windows (mingw-w64): -static so cidforge.exe needs no DLL beyond the
# system ones. BSD make expands the nested name too.
LDLIBS_Windows_NT = -static
LDLIBS ?= $(LDLIBS_$(OS))
CFLAGS = -O2 $(STD) -Wall -Wextra -Wpedantic $(WERROR) -D_FILE_OFFSET_BITS=64 $(CPPFLAGS)

SRC = cid.c sha256.c dagpb.c import.c store.c dag.c http.c os_win.c
HDR = cid.h sha256.h dagpb.h import.h store.h dag.h http.h os.h
TESTS = test_cid test_dagpb test_import test_depth test_store test_fuzz test_http

cidforge: cidforge.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ cidforge.c $(SRC) $(LDLIBS)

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

.PHONY: test clean
test: cidforge gen $(TESTS)
	./test_cid
	./test_dagpb
	./test_import
	./test_depth
	./test_store
	./test_fuzz
	./test_http
	sh ./test_cli.sh

clean:
	rm -f cidforge gen $(TESTS)
	rm -f *.exe
	rm -rf *.dSYM

CC ?= cc
# -Werror opt-in (make WERROR=-Werror): new compilers add warnings.
WERROR ?=
STD ?= -std=c11
# Windows (mingw-w64): -static so cidforge.exe needs no DLL beyond the
# system ones. BSD make expands the nested name too.
LDLIBS_Windows_NT = -static
LDLIBS ?= $(LDLIBS_$(OS))
CFLAGS = -O2 $(STD) -Wall -Wextra -Wpedantic $(WERROR) -D_FILE_OFFSET_BITS=64 $(CPPFLAGS)

SRC = cid.c sha256.c dagpb.c import.c os_win.c
HDR = cid.h sha256.h dagpb.h import.h os.h
TESTS = test_cid test_dagpb test_import

gen: gen.c testgen.h
	$(CC) $(CFLAGS) -o $@ gen.c $(LDLIBS)

test_cid: test_cid.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_cid.c $(SRC) $(LDLIBS)

test_dagpb: test_dagpb.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_dagpb.c $(SRC) $(LDLIBS)

test_import: test_import.c testgen.h $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_import.c $(SRC) $(LDLIBS)

.PHONY: test clean
test: gen $(TESTS)
	./test_cid
	./test_dagpb
	./test_import

clean:
	rm -f gen $(TESTS)
	rm -f *.exe
	rm -rf *.dSYM

CC ?= cc
# -Werror opt-in (make WERROR=-Werror): new compilers add warnings.
WERROR ?=
STD ?= -std=c11
# Windows (mingw-w64): -static so cidforge.exe needs no DLL beyond the
# system ones. BSD make expands the nested name too.
LDLIBS_Windows_NT = -static
LDLIBS ?= $(LDLIBS_$(OS))
CFLAGS = -O2 $(STD) -Wall -Wextra -Wpedantic $(WERROR) -D_FILE_OFFSET_BITS=64 $(CPPFLAGS)

SRC = cid.c sha256.c dagpb.c os_win.c
HDR = cid.h sha256.h dagpb.h os.h
TESTS = test_cid test_dagpb

test_cid: test_cid.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_cid.c $(SRC) $(LDLIBS)

test_dagpb: test_dagpb.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ test_dagpb.c $(SRC) $(LDLIBS)

.PHONY: test clean
test: $(TESTS)
	./test_cid
	./test_dagpb

clean:
	rm -f $(TESTS)
	rm -f *.exe
	rm -rf *.dSYM

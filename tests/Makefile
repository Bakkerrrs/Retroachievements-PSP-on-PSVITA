# Host-side tests. Uses the system compiler, not psp-gcc, but includes the real
# PSPSDK headers so the types match what the PRX is built against.

PSPSDK := $(shell psp-config --pspsdk-path)

RC_DIR  = ../third_party/rcheevos
RC_SRCS = $(addprefix $(RC_DIR)/src/rcheevos/,trigger.c condset.c condition.c \
          operand.c memref.c value.c alloc.c format.c richpresence.c) $(RC_DIR)/src/rc_util.c

HOST_CC ?= cc
CFLAGS  = -std=c99 -Wall -Wextra -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast \
          -I$(PSPSDK)/include -I../src -I../config -DRA_RC_SHIM_NO_LIBC_NAMES -DNDEBUG \
          -I../third_party/rcheevos/include -I../third_party/rcheevos/src \
          -I../third_party/rcheevos/src/rcheevos

# rahash.c and md5.c: the hash RA identifies the game by. Both disc paths are
# redirected to temporary files so the algorithm can be checked against an MD5
# computed elsewhere (see the disc-hash test).
HASH_PATHS = -DRA_HASH_SFO='"rahash_sfo_tmp.bin"' \
             -DRA_HASH_EBOOT='"rahash_eboot_tmp.bin"'

SRC = host_test.c ../src/util.c ../src/logger.c ../src/config.c ../src/notify.c ../src/rc_shim.c ../src/cheevos.c ../src/rp.c ../src/rahash.c $(RC_DIR)/src/rhash/md5.c $(RC_SRCS)

# The headers are prerequisites too, and that is not pedantry: the compile-time
# defaults live in config/addresses.h, so without this, changing one leaves the
# old binary in place and the test reports the OLD default as if it were the new
# one. That is a false pass on exactly the thing the defaults test exists to
# pin down.
HDRS = $(wildcard ../src/*.h ../config/*.h)

.PHONY: all run clean

all: host_test

host_test: $(SRC) $(HDRS)
	$(HOST_CC) $(CFLAGS) $(HASH_PATHS) -I$(RC_DIR)/src/rhash -o $@ $(SRC) -lm

run: host_test
	./host_test

clean:
	rm -f host_test auth_test auth_test_tmp.txt rahash_sfo_tmp.bin rahash_eboot_tmp.bin
	rm -rf .bench

# ----------------------------------------------------- credentials reader
#
#     make -C tests auth-run
#
# Compiles ra_api.c (the VITA module, not the PSP one) with the system compiler,
# against the substitute headers in vitastub/. sceIo* become real files and
# ra_net_post a canned response: read -> login -> rewrite -> re-read can be
# exercised with no console, no network and no account.
#
# Case 1 reads dist/ra_psp_auth.txt.EXAMPLE from disk, so breaking the example
# file breaks this test.
AUTH_SRC    = auth_test.c ../third_party/rcheevos/src/rhash/md5.c \
              ../route-a/vita/ra_notify/src/setjson.c \
              ../route-a/vita/ra_notify/src/inflate.c
AUTH_CFLAGS = -std=gnu99 -Wall -Wextra -Ivitastub \
              -I../route-a/vita/ra_notify/src \
              -I../third_party/rcheevos/src/rhash

auth_test: $(AUTH_SRC) ../route-a/vita/ra_notify/src/ra_api.c ../dist/ra_psp_auth.txt.EXAMPLE
	$(HOST_CC) $(AUTH_CFLAGS) -o $@ $(AUTH_SRC)

.PHONY: auth-run
auth-run: auth_test
	./auth_test

# ------------------------------------------------------------ memory bench
#
#     make -C tests bench DEFS=/path/definitions.txt
#
# Measures how much arena a real set consumes, with and without shared memrefs.
# rcheevos' calls are redirected to the plugin's allocator so the number is the
# console's. See tests/arena_bench.c.
#
# A large arena on purpose: it measures how much is NEEDED, not whether it fits
# in today's.
BENCH_CFLAGS = -std=c99 -DNDEBUG -DRA_RC_SHIM_NO_LIBC_NAMES \
               -DRA_RC_ARENA_SIZE='(16*1024*1024)' \
               -I$(PSPSDK)/include -I../src -I../config \
               -I$(RC_DIR)/include -I$(RC_DIR)/src -I$(RC_DIR)/src/rcheevos
RC_REDIRECT  = -Dmalloc=ra_rc_alloc -Dcalloc=ra_rc_calloc \
               -Drealloc=ra_rc_realloc -Dfree=ra_rc_free_noop

.PHONY: bench
bench:
	@test -n "$(DEFS)" || { echo "usage: make -C tests bench DEFS=/path/definitions.txt"; exit 2; }
	@mkdir -p .bench
	@for f in $(RC_SRCS); do \
	  $(HOST_CC) $(BENCH_CFLAGS) $(RC_REDIRECT) -c -o .bench/`basename $$f .c`.o $$f || exit 1; \
	done
	@$(HOST_CC) $(BENCH_CFLAGS) -o .bench/arena_bench arena_bench.c .bench/*.o \
	   ../src/rc_shim.c ../src/util.c -lm
	@./.bench/arena_bench "$(DEFS)"

clean-bench:
	rm -rf .bench

# ------------------------------------------------------- chunked HTTP body
#
#     make -C tests httpbody-run
#
# The body extractor for chunked responses (r=patch is 226 KB in seven chunks).
# It is a VITA-side module, but it includes no psp2/* precisely so it can be
# tested here: what breaks a state machine like this is a `\r\n\r\n` or a chunk
# size split across two reads, and that reproduces by feeding it byte by byte,
# not by playing on the console.
#
# The real-response case needs tests/patch_wire.bin, which is not versioned. It
# is generated with tools/capture_patch.py; without it, that case is skipped and
# says so.
.PHONY: httpbody httpbody-run

httpbody: httpbody_test

httpbody_test: httpbody_test.c ../route-a/vita/ra_notify/src/httpbody.c \
               ../route-a/vita/ra_notify/src/httpbody.h
	$(HOST_CC) -std=c99 -Wall -Wextra -O1 -o $@ httpbody_test.c

httpbody-run: httpbody_test
	./httpbody_test

# ----------------------------------------------------- r=patch JSON -> set
#
#     make -C tests setjson-run
#
# The converter from r=patch JSON to the definitions the plugin reads. Like
# httpbody.c it is a VITA-side module with no psp2 header, so it can be tested
# here.
#
# The case that matters compares its output against tools/ra_fetch.py's over the
# SAME 226 KB JSON: the script is the format's de facto specification, so if the
# two files match byte for byte, the C parser does what the Python one does. The
# oracle's two files are generated by setjson_oracle.py and are not versioned;
# without them that case is skipped and says so.
.PHONY: setjson setjson-run oracle

setjson: setjson_test

setjson_test: setjson_test.c ../route-a/vita/ra_notify/src/setjson.c \
              ../route-a/vita/ra_notify/src/setjson.h
	$(HOST_CC) -std=c99 -Wall -Wextra -O1 -o $@ setjson_test.c

oracle:
	python3 setjson_oracle.py

setjson-run: setjson_test
	./setjson_test

# ------------------------------------------------------ hand-written gzip
#
#     python3 tests/inflate_fixtures.py     # generates the fixtures, once
#     make -C tests inflate-run
#
# The gzip inflater (DEFLATE, RFC 1951). It had to be written because there is no
# USER-mode decompressor on the Vita: ksceGzipDecompress is kernel-mode and this
# module is user-mode. See route-a/vita/ra_notify/src/inflate.h.
#
# The case that governs is the last: the ~20800 bytes the server REALLY sends,
# which have to produce the JSON's ~225900 byte for byte. An inflate with a bug
# does not give "nearly" the file, it gives garbage from the first misread symbol
# on.
#
# The tests/fixtures/ cases are not versioned (they are RA data and generated
# noise); without them the test skips each case and says so.
.PHONY: inflate inflate-run fixtures

inflate: inflate_test

inflate_test: inflate_test.c ../route-a/vita/ra_notify/src/inflate.c \
              ../route-a/vita/ra_notify/src/inflate.h
	$(HOST_CC) -std=c99 -Wall -Wextra -O1 -o $@ inflate_test.c

fixtures:
	python3 inflate_fixtures.py

inflate-run: inflate_test
	./inflate_test

# ------------------------------------------------- how much arena is DEAD
#
#     make -C tests churn DEFS=/path/definitions.txt [RP=/path/script.rp]
#
# Answers the question docs/devlog/12-open-items.md leaves open: how much of the
# arena is really churn, and whether rich presence would fit with an allocator
# that frees. See tests/churn_bench.c -- it does NOT implement an allocator, it
# measures the bound. richpresence.c can be passed in from outside with
# RP_SRC=/path/richpresence.c; by default the vendored one is used.
RP_SRC ?= $(RC_DIR)/src/rcheevos/richpresence.c

.PHONY: churn
churn:
	@test -n "$(DEFS)" || { echo "usage: make -C tests churn DEFS=/path/definitions.txt [RP=/path/script.rp]"; exit 2; }
	@mkdir -p .bench
	@for f in $(RC_SRCS) $(RP_SRC); do \
	  $(HOST_CC) $(BENCH_CFLAGS) $(RC_REDIRECT) -c -o .bench/churn_`basename $$f .c`.o $$f || exit 1; \
	done
	@$(HOST_CC) $(BENCH_CFLAGS) -o .bench/churn_bench churn_bench.c .bench/churn_*.o \
	   ../src/util.c -lm
	@./.bench/churn_bench "$(DEFS)" $(RP)

# --------------------- rich presence under the console's conditions
#
#     make -C tests rp-run RP=/path/script.RP.TXT
#
# The REAL arena (320 KB) with rcheevos allocating FROM that arena, which is the
# combination neither the bench nor host_test had. See tests/rp_test.c.
RP_CFLAGS = -std=c99 -Wall -Wextra -DNDEBUG -DRA_RC_SHIM_NO_LIBC_NAMES \
            -I$(PSPSDK)/include -I../src -I../config \
            -I$(RC_DIR)/include -I$(RC_DIR)/src -I$(RC_DIR)/src/rcheevos

.PHONY: rp-run
rp-run:
	@test -n "$(RP)" || { echo "usage: make -C tests rp-run RP=/path/script.RP.TXT"; exit 2; }
	@mkdir -p .bench
	@for f in $(RC_SRCS); do \
	  $(HOST_CC) $(RP_CFLAGS) $(RC_REDIRECT) -c -o .bench/rp_`basename $$f .c`.o $$f || exit 1; \
	done
	@$(HOST_CC) $(RP_CFLAGS) -o .bench/rp_test rp_test.c .bench/rp_*.o \
	   ../src/rp.c ../src/rc_shim.c -lm
	@./.bench/rp_test "$(RP)"

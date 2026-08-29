# ra_psp - PRX build
#
# Builds a kernel-mode PRX for ARK-4 / PRO-style GAME plugin loading.
#
# USE_KERNEL_LIBS=1 makes pspsdk's build_prx.mak link with
#   -nostdlib -lpspdebug -lpspdisplay_driver -lpspctrl_driver -lpspmodinfo \
#   -lpspsdk -lpspkernel
# libpspkernel.a is what provides InitForKernel, LoadCoreForKernel,
# SysMemForKernel, IoFileMgrForKernel, ThreadManForKernel and UtilsForKernel,
# i.e. every stub this plugin imports.
#
# exports.o is listed explicitly: build_prx.mak knows how to turn a .exp into a
# .c (psp-build-exports) but does not add it to OBJS for you.

TARGET = ra_psp

OBJS = main.o     \
       logger.o   \
       memory.o   \
       game.o     \
       watch.o    \
       ra_map.o   \
       dump.o     \
       config.o   \
       mailbox.o  \
       notify.o  \
       cheevos.o \
       rahash.o  \
       md5.o     \
       rc_shim.o \
       rp.o \
       $(RC_OBJS) \
       util.o     \
       exports.o

INCDIR = ../config ../third_party/rcheevos/include ../third_party/rcheevos/src \
         ../third_party/rcheevos/src/rcheevos ../third_party/rcheevos/src/rhash

# Vendored rcheevos. It is compiled with ITS OWN flags and not ours:
#
#  -DNDEBUG      drops assert(), which under -nostdlib would want __assert_func.
#  no -Wall      it is third-party code; its warnings are not our debt and would
#                bury the plugin's, which are.
#
# See docs/devlog/09-rcheevos-viability.md for the measurement showing this is
# all that is needed.
RC_DIR    = ../third_party/rcheevos
RC_CFLAGS = -Os -G0 -std=c99 -fno-pic -mno-check-zero-division -DNDEBUG \
            -I$(RC_DIR)/include -I$(RC_DIR)/src -I$(RC_DIR)/src/rcheevos
RC_OBJS   = rc_trigger.o rc_condset.o rc_condition.o rc_operand.o \
            rc_richpresence.o \
            rc_memref.o rc_value.o rc_alloc.o rc_format.o rc_util.o

CFLAGS  = -Os -G0 -Wall -Wextra -std=c99 -fno-pic -mno-check-zero-division
ASFLAGS = $(CFLAGS)

BUILD_PRX   = 1
PRX_EXPORTS = exports.exp

USE_KERNEL_LIBS = 1
USE_KERNEL_LIBC = 1

# ARK-4 targets 6.60/6.61 firmware.
PSP_FW_VERSION = 660

# -lgcc brings in the double-precision soft-float (__adddf3, __muldf3, ...) and
# __udivdi3, which rcheevos needs and which -nostdlib leaves out. They are in the
# toolchain's own lib/gcc/psp/*/libgcc.a: there is nothing to implement.
LIBS = -lgcc

EXTRA_CLEAN = exports.c

PSPSDK := $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak

# main.c stamps __DATE__ and __TIME__ into the banner, and that stamp is how a
# log gets matched to the binary that produced it. Make alone would leave main.o
# untouched when only another file changed, so the banner would advertise an old
# build -- which happened, and briefly made a fresh run look like a stale one.
# Depending on every other object makes the stamp mean what it says.
# The explicit rule beats the pattern rule, so rc_util.o is not looked for in
# src/rcheevos/util.c (which does not exist).
rc_util.o: $(RC_DIR)/src/rc_util.c
	$(CC) $(RC_CFLAGS) -c -o $@ $<

# The MD5 for the disc hash (see rahash.h). It is the SAME md5.c the Vita side
# uses to sign unlocks: if the two hashes came from different code, a bug in one
# would not show up in the other.
md5.o: $(RC_DIR)/src/rhash/md5.c
	$(CC) $(RC_CFLAGS) -I$(RC_DIR)/src/rhash -c -o $@ $<

rc_%.o: $(RC_DIR)/src/rcheevos/%.c
	$(CC) $(RC_CFLAGS) -c -o $@ $<

main.o: $(filter-out main.o,$(OBJS)) ../config/addresses.h

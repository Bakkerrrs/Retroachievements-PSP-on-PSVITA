# ra_psp - top level
#
# Two halves with two different toolchains:
#
#     make psp     the PSP kernel plugin        needs PSPSDK   (psp-config)
#     make vita    the four Vita modules        needs VitaSDK  ($VITASDK)
#     make test    host tests                   needs a C compiler, nothing else
#     make         all of the above that it can
#
# Each target checks for its own toolchain and says what is missing, so having
# only one of the two installed is a normal thing to do and not an error.
#
# See docs/install.md, and .github/workflows/build.yml for the exact containers
# CI uses.

VITA_MODULES = route-a/vita/ra_notify \
               route-a/vita/ra_fetch \
               route-a/vita/ra_adren \
               route-a/vita/spike_a2

.PHONY: all psp vita test clean rebuild dist check-pspsdk check-vitasdk

all: psp vita

psp: check-pspsdk
	$(MAKE) -C src

# Each module is its own CMake project because each links a different set of
# Sony stubs -- that is the whole point of splitting them. Building them in a
# loop keeps that without asking anyone to remember four cmake invocations.
vita: check-vitasdk
	@for m in $(VITA_MODULES); do \
		echo "==> $$m"; \
		cmake -S $$m -B $$m/build >/dev/null || exit 1; \
		cmake --build $$m/build || exit 1; \
	done

# Host tests for the parts that are pure logic: the log formatter, the config
# and set parsers, the chunked-HTTP de-framer, the inflate, the arena. Built
# with the system compiler. Anything that touches PSP memory or the kernel can
# only be tested on hardware.
test:
	$(MAKE) -C tests run
	$(MAKE) -C tests auth-run
	$(MAKE) -C tests setjson-run
	$(MAKE) -C tests httpbody-run
	$(MAKE) -C tests inflate-run

clean:
	-$(MAKE) -C src clean
	-$(MAKE) -C tests clean
	rm -rf out
	@for m in $(VITA_MODULES); do rm -rf $$m/build; done

rebuild: clean all

check-pspsdk:
	@command -v psp-config >/dev/null 2>&1 || { \
		echo "error: psp-config not found on PATH."; \
		echo "       Install PSPSDK (https://github.com/pspdev/pspdev) and"; \
		echo "       make sure \$$PSPDEV/bin is on PATH."; \
		exit 1; }

check-vitasdk:
	@test -n "$$VITASDK" || { \
		echo "error: VITASDK is not set."; \
		echo "       Install VitaSDK (https://vitasdk.org) and export VITASDK."; \
		exit 1; }

# Lays out a directory you can copy onto the memory stick as-is.
#
# The layout mirrors docs/file-layout.md exactly: everything the project owns
# lives under RA/, and only the two loaders go where their loader expects them.
dist: all
	mkdir -p out/seplugins out/RA out/tai
	cp src/ra_psp.prx out/seplugins/
	cp dist/RA_PSP.TXT out/RA/
	cp dist/ra_psp_auth.txt.EXAMPLE out/RA/
	cp dist/INSTALL.txt out/
	@for m in $(VITA_MODULES); do cp $$m/build/*.suprx out/tai/ 2>/dev/null || true; done
	@echo
	@echo "Everything goes on the VITA. There is no second device: what the PSP"
	@echo "side calls ms0:/ is ux0:pspemu/ seen from the Vita."
	@echo
	@echo "  out/seplugins/ -> ux0:pspemu/seplugins/"
	@echo "  out/RA/        -> ux0:pspemu/RA/"
	@echo "  out/tai/       -> ur0:tai/"
	@echo
	@echo "Then two lines. In ux0:pspemu/seplugins/game.txt (create it if missing):"
	@echo
	@echo "  ms0:/seplugins/ra_psp.prx 1"
	@echo
	@echo "and in ur0:tai/config.txt:"
	@echo
	@echo "  *main"
	@echo "  ur0:tai/ra_spike_a2.suprx"
	@echo "  *PSPEMUCFW"
	@echo "  ur0:tai/ra_adren.suprx"
	@echo
	@echo "Rename out/RA/ra_psp_auth.txt.EXAMPLE to ra_psp_auth.txt and put your"
	@echo "RetroAchievements user and password in it. The password is replaced by"
	@echo "an API token on the first successful login."

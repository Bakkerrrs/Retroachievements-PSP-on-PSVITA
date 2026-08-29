/*
 * ra_psp - route-a/vita/ra_notify/src/mspath.c
 *
 * See mspath.h. The five locations come from reading Adrenaline
 * (getPspemuMemoryStickLocation), not from trial and error.
 */

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>

#include "mspath.h"

static const char *const k_roots[RA_MS_ROOTS] = {
	"ux0:pspemu", "ur0:pspemu", "imc0:pspemu", "xmc0:pspemu", "uma0:pspemu",
};

const char *ra_ms_root(int i)
{
	return (i >= 0 && i < RA_MS_ROOTS) ? k_roots[i] : 0;
}

int ra_ms_compose(int i, const char *rel, char *out, int out_size)
{
	if (i < 0 || i >= RA_MS_ROOTS)
		return 0;
	sceClibSnprintf(out, (unsigned)out_size, "%s/%s", k_roots[i], rel);
	return 1;
}

int ra_ms_find(const char *rel, char *out, int out_size)
{
	int i;

	for (i = 0; i < RA_MS_ROOTS; i++) {
		SceUID fd;

		if (!ra_ms_compose(i, rel, out, out_size))
			continue;
		fd = sceIoOpen(out, SCE_O_RDONLY, 0);
		if (fd >= 0) {
			sceIoClose(fd);
			return 1;
		}
	}
	out[0] = '\0';
	return 0;
}

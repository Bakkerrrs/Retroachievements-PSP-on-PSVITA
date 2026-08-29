#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "dump.h"
#include "memory.h"
#include "ra_map.h"
#include "logger.h"
#include "util.h"

#define RA_DUMP_CHUNK 4096
#define RA_DUMP_PATH_SIZE 96

typedef struct {
	u32  addr;
	u32  size;
	char name[RA_DUMP_NAME_SIZE];
} ra_dump_req;

static ra_dump_req g_queue[RA_DUMP_MAX_QUEUED];
static int         g_queued;
static int         g_auto;
static u32         g_delay_ms;

static u8 g_chunk[RA_DUMP_CHUNK];

/* FAT-safe, uppercase, at most RA_DUMP_NAME_SIZE-1 characters. */
static void sanitize_name(const char *in, char *out, unsigned int out_size)
{
	unsigned int i = 0;

	if (in == NULL)
		in = "DUMP";

	while (in[i] && i + 1 < out_size) {
		char c = in[i];
		if (c >= 'a' && c <= 'z')
			c = (char)(c - ('a' - 'A'));
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
			c = '_';
		out[i] = c;
		i++;
	}
	if (i == 0)
		out[i++] = 'D';
	out[i] = '\0';
}

int ra_dump_queue(u32 addr, u32 size, const char *name)
{
	ra_dump_req *r;

	if (g_queued >= RA_DUMP_MAX_QUEUED || size == 0)
		return 0;

	r = &g_queue[g_queued];
	r->addr = addr;
	r->size = size;
	sanitize_name(name, r->name, sizeof(r->name));
	g_queued++;
	return 1;
}

void ra_dump_set_auto(int enable)
{
	g_auto = enable ? 1 : 0;
}

void ra_dump_set_delay(u32 delay_ms)
{
	g_delay_ms = delay_ms;
}

u32 ra_dump_delay(void)
{
	return g_delay_ms;
}

int ra_dump_pending(void)
{
	return g_queued + (g_auto ? 1 : 0);
}

/* The dump lands next to the log, on whichever device the logger resolved. */
static int build_path(const char *name, u32 addr, char *out, unsigned int out_size)
{
	char filename[32];
	unsigned int n;

	if (ra_log_path()[0] == '\0')
		return 0;

	n = ra_strlcpy(filename, "RA_", sizeof(filename));
	n += ra_strlcpy(filename + n, name, sizeof(filename) - n);
	n += ra_strlcpy(filename + n, "_", sizeof(filename) - n);
	{
		/* 8 hex digits of the address, so repeated runs do not collide and
		 * the file says what it contains. */
		static const char hex[] = "0123456789ABCDEF";
		int i;
		for (i = 7; i >= 0 && n + 1 < sizeof(filename); i--) {
			filename[n++] = hex[(addr >> (i * 4)) & 0xF];
		}
		filename[n] = '\0';
	}
	ra_strlcpy(filename + n, ".BIN", sizeof(filename) - n);

	return ra_sibling_path(ra_log_path(), filename, out, out_size);
}

static int dump_range(u32 addr, u32 size, const char *name)
{
	char path[RA_DUMP_PATH_SIZE];
	SceUID fd;
	u32 done = 0;
	u32 unreadable = 0;
	u32 fnv = 2166136261u; /* FNV-1a 32-bit offset basis */

	if (size > RA_DUMP_MAX_BYTES) {
		ra_log_printf("[RA-PSP] dump '%s': size 0x%08" RA_PRIX32 " clamped to 0x%08" RA_PRIX32 "\n",
			      name, size, (u32)RA_DUMP_MAX_BYTES);
		size = RA_DUMP_MAX_BYTES;
	}

	if (!build_path(name, addr, path, sizeof(path))) {
		ra_log_printf("[RA-PSP] dump '%s': no writable device\n", name);
		return 0;
	}

	fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	if (fd < 0) {
		ra_log_printf("[RA-PSP] dump '%s': cannot create %s (%d)\n",
			      name, path, fd);
		return 0;
	}

	while (done < size) {
		u32 want = size - done;
		u32 got;
		u32 i;

		if (want > RA_DUMP_CHUNK)
			want = RA_DUMP_CHUNK;

		got = ra_mem_read(addr + done, g_chunk, want);
		if (got != want) {
			/* Keep the file positionally faithful: an unreadable chunk
			 * becomes zeros rather than shifting everything after it. */
			memset(g_chunk, 0, want);
			unreadable += want;
		}

		for (i = 0; i < want; i++) {
			fnv ^= g_chunk[i];
			fnv *= 16777619u;
		}

		if (sceIoWrite(fd, g_chunk, want) != (int)want) {
			ra_log_printf("[RA-PSP] dump '%s': write failed at +0x%08" RA_PRIX32 "\n",
				      name, done);
			break;
		}
		done += want;
	}

	sceIoClose(fd);

	ra_log_printf("[RA-PSP] dump '%s': 0x%08" RA_PRIX32 " + 0x%08" RA_PRIX32 " bytes -> %s\n",
		      name, addr, done, path);
	{
		u32 ra_addr;
		if (ra_map_from_psp(addr, &ra_addr))
			ra_log_printf("[RA-PSP]   RA address of the start: 0x%08" RA_PRIX32 "\n",
				      ra_addr);
	}
	ra_log_printf("[RA-PSP]   fnv1a32=0x%08" RA_PRIX32 " unreadable=0x%08" RA_PRIX32 " bytes\n",
		      fnv, unreadable);

	return done > 0;
}

void ra_dump_run(u32 data_start, u32 data_size)
{
	int i;

	if (!ra_dump_pending())
		return;

	if (g_delay_ms > 0) {
		ra_log_printf("[RA-PSP] dump: waiting %" RA_PRIu32 " ms before dumping, bring the "
			      "game to the state you want to capture\n", g_delay_ms);
		ra_log_flush();
		sceKernelDelayThread(g_delay_ms * 1000);
	}

	for (i = 0; i < g_queued; i++)
		dump_range(g_queue[i].addr, g_queue[i].size, g_queue[i].name);

	if (g_auto) {
		if (data_size == 0)
			ra_log_write("[RA-PSP] dump_auto: main module data+bss unknown, "
				     "skipped\n");
		else
			dump_range(data_start, data_size, "DATABSS");
	}

	ra_log_flush();
}

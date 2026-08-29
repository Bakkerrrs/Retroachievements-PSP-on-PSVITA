#include <pspkernel.h>
#include <pspinit.h>
#include <pspiofilemgr.h>
#include <psploadcore.h>

#include "game.h"
#include "memory.h"
#include "logger.h"
#include "util.h"

/*
 * Module list walking
 * -------------------
 * PSPSDK exposes sceKernelFindModuleByName/ByUID/ByAddress (stubs confirmed in
 * pspsdk/src/kernel/LoadCoreForKernel.S) and SceModule carries a `next` pointer
 * (pspsdk/src/kernel/psploadcore.h), so we can enumerate by walking the list.
 *
 * sceKernelGetModuleIdListForKernel() is DECLARED in psploadcore.h but has NO
 * stub in LoadCoreForKernel.S, so it cannot be linked. Do not use it.
 *
 * SETTLED ON HARDWARE: the list is append-ordered and sceSystemMemoryManager is
 * the head. A run on Adrenaline (ULES00468) walked 42 modules from sysmem and 1
 * from our own module, so we now walk the sysmem chain only.
 */

#define RA_MODULE_WALK_LIMIT 256

/* Provenance: ARK-4 common/include/ark.h
 *     #define GAME_TEXT (USER_BASE + 0x4000)  // game's main elf load address
 * Used only as a diagnostic marker, never as an assumption. */
#define RA_EXPECTED_GAME_TEXT 0x08804000u

/* SCE_MODULE_KERNEL, pspsdk/src/kernel/psploadcore.h enum SceModulePrivilegeLevel */
#define RA_MODULE_ATTR_KERNEL 0x1000

const char *ra_game_apitype_name(int apitype)
{
	/* Values cross-checked against the runlevel helpers in
	 * ARK-4 core/systemctrl/src/plugin.c (isVshRunlevel, isUmdRunlevel,
	 * isPopsRunlevel, isHomebrewRunlevel). */
	switch (apitype) {
	case 0x120: case 0x123: case 0x124: case 0x125: case 0x126:
	case 0x130: case 0x160:
	case 0x110: case 0x111: case 0x112: case 0x113: case 0x114: case 0x115:
		return "umd/disc";
	case 0x141: case 0x152:
		return "homebrew/eboot";
	case 0x144: case 0x155:
		return "pops/ps1";
	default:
		if (apitype >= 0x200)
			return "vsh/xmb";
		return "unknown";
	}
}

/* ------------------------------------------------------------------ disc id */

/*
 * disc0:/UMD_DATA.BIN starts with the disc identifier in the form
 * "ULUS-01234", i.e. 4 characters of prefix, a '-' delimiter, then 5 digits.
 *
 * Provenance: ARK-4 core/systemctrl/src/gameinfo.c readGameIdFromDisc()
 *     sceIoRead(disc, game_id, 4);            // prefix
 *     sceIoLseek32(disc, 1, PSP_SEEK_CUR);    // delimiter
 *     sceIoRead(disc, game_id + 0x4, 5);      // number
 *
 * Under ARK-4 the ISO driver (Inferno) emulates disc0:, so this also works for
 * games launched from an ISO/CSO, not just from a physical UMD.
 */
static int read_disc_id_from_umd_data(char *out, unsigned int out_size)
{
	char raw[10];
	SceUID fd;
	int n;

	fd = sceIoOpen("disc0:/UMD_DATA.BIN", PSP_O_RDONLY, 0777);
	if (fd < 0)
		return 0;
	n = sceIoRead(fd, raw, sizeof(raw));
	sceIoClose(fd);

	if (n < (int)sizeof(raw))
		return 0;
	if (raw[4] != '-')
		return 0; /* unexpected layout; let another source try */

	if (out_size < 10)
		return 0;
	memcpy(out, raw, 4);
	memcpy(out + 4, raw + 5, 5);
	out[9] = '\0';
	return 1;
}

/*
 * Minimal PARAM.SFO reader, used as a fallback when disc0: is not available.
 *
 * The PSF container layout (magic 0x46535000 = "\0PSF") is:
 *   0x00 u32 magic
 *   0x04 u32 version
 *   0x08 u32 key_table_offset
 *   0x0C u32 data_table_offset
 *   0x10 u32 index_entry_count
 *   0x14 index entries, 16 bytes each:
 *          u16 key_offset (relative to key_table_offset)
 *          u16 data_format
 *          u32 data_used_length
 *          u32 data_total_length
 *          u32 data_offset (relative to data_table_offset)
 *
 * This is a community-documented format, not something exposed by PSPSDK. It is
 * isolated here so that if it turns out to be wrong on hardware only this
 * function has to change; UMD_DATA.BIN remains the primary source.
 */
#define RA_SFO_MAX 4096

static int read_disc_id_from_sfo(const char *path, char *out, unsigned int out_size)
{
	/* Explicit alignment: the header fields are read with 16/32-bit loads and
	 * an unaligned load faults on MIPS. */
	static u8 buf[RA_SFO_MAX] __attribute__((aligned(4)));
	SceUID fd;
	int n;
	u32 key_table, data_table, count, i;

	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0)
		return 0;
	n = sceIoRead(fd, buf, sizeof(buf));
	sceIoClose(fd);

	if (n < 0x14)
		return 0;

	if (!(buf[0] == 0x00 && buf[1] == 'P' && buf[2] == 'S' && buf[3] == 'F'))
		return 0;

	key_table  = *(const u32 *)(buf + 0x08);
	data_table = *(const u32 *)(buf + 0x0C);
	count      = *(const u32 *)(buf + 0x10);

	if (count > 256)
		return 0;

	for (i = 0; i < count; i++) {
		u32 entry = 0x14 + i * 16;
		u32 key_off, data_off, data_len;
		const char *key;

		if (entry + 16 > (u32)n)
			return 0;

		key_off  = key_table + *(const u16 *)(buf + entry);
		data_len = *(const u32 *)(buf + entry + 4);
		data_off = data_table + *(const u32 *)(buf + entry + 12);

		if (key_off >= (u32)n || data_off >= (u32)n)
			continue;

		key = (const char *)(buf + key_off);
		if (ra_strcmp(key, "DISC_ID") != 0)
			continue;

		if (data_len == 0 || data_off + data_len > (u32)n)
			return 0;

		/* PSF string values are NUL-terminated inside data_used_length, but
		 * ra_strlcpy re-terminates defensively in case they are not. */
		if (data_len > out_size)
			data_len = out_size;
		{
			char tmp[RA_GAME_ID_SIZE];
			unsigned int copy = data_len;
			if (copy > sizeof(tmp) - 1)
				copy = sizeof(tmp) - 1;
			memcpy(tmp, buf + data_off, copy);
			tmp[copy] = '\0';
			ra_strlcpy(out, tmp, out_size);
		}
		return out[0] != '\0';
	}
	return 0;
}

void ra_game_identify(ra_game_info *info)
{
	const char *boot;
	char sfo_path[RA_GAME_PATH_SIZE];

	memset(info, 0, sizeof(*info));

	info->apitype = sceKernelInitApitype();

	boot = sceKernelInitFileName();
	ra_strlcpy(info->boot_path, boot ? boot : "", sizeof(info->boot_path));

	if (read_disc_id_from_umd_data(info->disc_id, sizeof(info->disc_id))) {
		ra_strlcpy(info->disc_id_source, "disc0:/UMD_DATA.BIN",
			   sizeof(info->disc_id_source));
		return;
	}

	if (read_disc_id_from_sfo("disc0:/PSP_GAME/PARAM.SFO",
				  info->disc_id, sizeof(info->disc_id))) {
		ra_strlcpy(info->disc_id_source, "disc0:PARAM.SFO",
			   sizeof(info->disc_id_source));
		return;
	}

	if (info->boot_path[0] &&
	    ra_sibling_path(info->boot_path, "PARAM.SFO", sfo_path, sizeof(sfo_path)) &&
	    read_disc_id_from_sfo(sfo_path, info->disc_id, sizeof(info->disc_id))) {
		ra_strlcpy(info->disc_id_source, "boot dir PARAM.SFO",
			   sizeof(info->disc_id_source));
		return;
	}

	/* Not resolved. Notably, EBOOT.PBP games keep PARAM.SFO *inside* the PBP
	 * container, which this reader does not unpack. ARK-4 exposes
	 * sctrlGetInitPARAM("DISC_ID", ...) for that case, but using it would add
	 * a hard link-time dependency on libpspsystemctrl_kernel. Deliberately
	 * left for a later phase; see docs/devlog/02-risks-and-experiments.md. */
	ra_strlcpy(info->disc_id_source, "unresolved", sizeof(info->disc_id_source));
}

/* ----------------------------------------------------------- module walking */

static int ptr_is_walkable(const void *p)
{
	u32 a = (u32)p;

	if (a == 0 || (a & 3u) != 0)
		return 0;

	/* Module control blocks live in kernel RAM. Accept anything inside a
	 * region we discovered, plus the documented kernel window as a fallback
	 * in case the partition query failed.
	 * Provenance: ARK-4 common/include/ark.h KERNEL_BASE 0x88000000,
	 * KERNEL_SIZE 4 MB. */
	if (ra_mem_region_of(a) != NULL)
		return 1;

	a = RA_MEM_NORMALIZE(a);
	return (a >= 0x08000000u && a < 0x08800000u);
}

typedef void (*module_visit_fn)(SceModule *mod, void *ctx);

static int walk_from(SceModule *start, module_visit_fn visit, void *ctx)
{
	SceModule *mod = start;
	int count = 0;

	while (mod != NULL && count < RA_MODULE_WALK_LIMIT) {
		if (!ptr_is_walkable(mod))
			break;
		/* Real hardware produced a trailing all-zero entry at the end of the
		 * chain (empty modname, text_addr 0). That is a control block being
		 * built or the end of the list, not a module: stop rather than walk
		 * into it. */
		if (mod->modname[0] == '\0' && mod->text_addr == 0)
			break;
		if (visit != NULL)
			visit(mod, ctx);
		count++;
		mod = mod->next;
	}
	return count;
}

typedef struct {
	int   printed;
	int   user_only;     /* visit_log: skip kernel modules */
	u32   min_text;      /* visit_find_main: reject anything smaller */
	u32   best_size;
	SceModule *best;
} scan_ctx;

/* Is this a user-mode module living in the user RAM partition? */
static int is_user_partition_module(SceModule *mod)
{
	const ra_mem_region *region;

	if (mod->attribute & RA_MODULE_ATTR_KERNEL)
		return 0;
	if (mod->text_addr == 0 || mod->text_size == 0)
		return 0;

	region = ra_mem_region_of(mod->text_addr);
	if (region == NULL || !region->game_visible)
		return 0;
	return ra_strcmp(region->name, "user") == 0;
}

static void visit_log(SceModule *mod, void *vctx)
{
	scan_ctx *ctx = (scan_ctx *)vctx;
	char name[RA_GAME_MODNAME_SIZE];

	if (ctx->user_only && !is_user_partition_module(mod))
		return;

	ra_strlcpy(name, mod->modname, sizeof(name));
	ra_log_printf("[RA-PSP]   name=%s attr=0x%04" RA_PRIX32 " text=0x%08" RA_PRIX32 " size=0x%08" RA_PRIX32 " "
		      "data=0x%08" RA_PRIX32 " bss=0x%08" RA_PRIX32 " thid=0x%08" RA_PRIX32 "\n",
		      name, (u32)mod->attribute, mod->text_addr, mod->text_size,
		      mod->data_size, mod->bss_size, (u32)mod->user_mod_thid);
	ctx->printed++;
}

static void visit_find_main(SceModule *mod, void *vctx)
{
	scan_ctx *ctx = (scan_ctx *)vctx;

	if (!is_user_partition_module(mod))
		return;

	/*
	 * Pick the LARGEST user module, not the lowest-addressed one.
	 *
	 * The first version of this used lowest text_addr, on the theory that the
	 * main executable loads first. Real hardware disproved it: on Adrenaline
	 * running ULES00468, sceKernelLibrary sits at 0x08800000 with a 0xB80
	 * text, below the game, and got selected 250 ms into boot -- before the
	 * game's EBOOT had even been loaded. Everything downstream then watched a
	 * system library's heap instead of game state.
	 *
	 * Size is a far better discriminator: system libraries mapped into the
	 * user partition are a few KB, while a retail EBOOT is hundreds of KB to
	 * several MB. min_text also acts as the "has the game appeared yet?"
	 * gate, so wait_for_main_module keeps polling instead of settling for a
	 * library.
	 */
	if (mod->text_size < ctx->min_text)
		return;

	if (ctx->best == NULL || mod->text_size > ctx->best_size) {
		ctx->best = mod;
		ctx->best_size = mod->text_size;
	}
}

int ra_game_log_module_list(int user_only)
{
	SceModule *sysmem = sceKernelFindModuleByName("sceSystemMemoryManager");
	scan_ctx ctx;
	int walked;

	memset(&ctx, 0, sizeof(ctx));
	ctx.user_only = user_only;

	/* Only the sysmem chain is walked now: on real hardware it yielded 42
	 * modules against 1 from our own module, which settles that
	 * sceSystemMemoryManager is the list head and our own module is the tail.
	 * Walking from both just printed duplicates. */
	ra_log_printf("[RA-PSP] module list (%s):\n",
		      user_only ? "user partition only" : "all");
	walked = walk_from(sysmem, visit_log, &ctx);

	ra_log_printf("[RA-PSP] walked %d modules, printed %d\n",
		      walked, ctx.printed);

	return ctx.printed;
}

static int find_main_module(ra_game_info *info, u32 min_text)
{
	SceModule *sysmem = sceKernelFindModuleByName("sceSystemMemoryManager");
	scan_ctx ctx;

	memset(&ctx, 0, sizeof(ctx));
	ctx.min_text = min_text;
	walk_from(sysmem, visit_find_main, &ctx);

	if (ctx.best == NULL)
		return 0;

	ra_strlcpy(info->main_module, ctx.best->modname, sizeof(info->main_module));
	info->text_addr = ctx.best->text_addr;
	info->text_size = ctx.best->text_size;
	info->data_size = ctx.best->data_size;
	info->bss_size  = ctx.best->bss_size;
	info->attribute = ctx.best->attribute;
	info->main_module_found = 1;
	return 1;
}

int ra_game_wait_for_main_module(ra_game_info *info, u32 timeout_ms, u32 poll_ms,
				 u32 min_text)
{
	u32 waited = 0;

	if (poll_ms == 0)
		poll_ms = 100;
	if (min_text == 0)
		min_text = 1;

	for (;;) {
		if (find_main_module(info, min_text)) {
			ra_log_printf("[RA-PSP] main user module appeared after %" RA_PRIu32 " ms\n",
				      waited);
			if (info->text_addr != RA_EXPECTED_GAME_TEXT) {
				ra_log_printf("[RA-PSP] note: text_addr 0x%08" RA_PRIX32 " differs from "
					      "the documented default 0x%08" RA_PRIX32 "\n",
					      info->text_addr, (u32)RA_EXPECTED_GAME_TEXT);
			}
			return 1;
		}
		if (waited >= timeout_ms)
			break;
		sceKernelDelayThread(poll_ms * 1000);
		waited += poll_ms;
	}

	ra_log_printf("[RA-PSP] no user module with text >= 0x%08" RA_PRIX32 " found after "
		      "%" RA_PRIu32 " ms\n", min_text, waited);
	return 0;
}

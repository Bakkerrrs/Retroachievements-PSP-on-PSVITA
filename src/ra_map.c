#include "ra_map.h"
#include "memory.h"
#include "logger.h"
#include "util.h"

u32 ra_map_to_psp(u32 ra_address)
{
	return ra_address + RA_MAP_PSP_MEMORY_OFFSET;
}

int ra_map_from_psp(u32 psp_address, u32 *ra_address)
{
	u32 a = RA_MEM_NORMALIZE(psp_address);

	if (a < RA_MAP_PSP_MEMORY_OFFSET)
		return 0;
	if (ra_address != NULL)
		*ra_address = a - RA_MAP_PSP_MEMORY_OFFSET;
	return 1;
}

void ra_map_log_summary(void)
{
	const ra_mem_region *user = NULL;
	int i;

	ra_log_printf("[RA-PSP] RA address mapping: psp = ra + 0x%08" RA_PRIX32 " "
		      "(PPSSPP PSP_MEMORY_OFFSET)\n", (u32)RA_MAP_PSP_MEMORY_OFFSET);

	for (i = 0; i < ra_mem_region_count(); i++) {
		const ra_mem_region *r = ra_mem_region_at(i);
		if (ra_strcmp(r->name, "user") == 0) {
			user = r;
			break;
		}
	}

	if (user == NULL) {
		ra_log_write("[RA-PSP] RA window: user partition unknown\n");
		return;
	}

	{
		u32 ra_lo, ra_hi;

		if (!ra_map_from_psp(user->start, &ra_lo) ||
		    !ra_map_from_psp(user->start + user->size - 1, &ra_hi)) {
			ra_log_write("[RA-PSP] RA window: user partition is below the "
				     "mapping offset\n");
			return;
		}

		ra_log_printf("[RA-PSP] RA window for the user partition: "
			      "0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 "\n", ra_lo, ra_hi);
		ra_log_printf("[RA-PSP] note: RA addresses below 0x%08" RA_PRIX32 " map into the "
			      "kernel partition on real hardware and are refused "
			      "unless allow_nongame is set\n", ra_lo);
	}
}

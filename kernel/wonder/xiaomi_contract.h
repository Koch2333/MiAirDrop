/* SPDX-License-Identifier: GPL-2.0 */
#ifndef MIAIRDROP_XIAOMI_CONTRACT_H
#define MIAIRDROP_XIAOMI_CONTRACT_H

#ifdef __KERNEL__
#include <linux/cred.h>
#include <linux/errno.h>
#include <linux/types.h>
/* AID_SYSTEM. system_server's WonderCnUtils writes wonder_enable from a
 * Xiaomi cloud switch (Settings.System cloud_wonder_cn_enabled), which is
 * unset or off on devices without stock AirDrop. */
static inline bool xiaomi_wonder_writer_is_system(void)
{
	return __kuid_val(current_euid()) == 1000;
}
#else
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
bool xiaomi_wonder_writer_is_system(void);
#endif

static inline int xiaomi_wonder_normalize_cap(u32 raw, u32 *normalized)
{
	u32 nss = (raw >> 15) & 15;

	if (!nss || nss > 8)
		return -ERANGE;
	*normalized = (raw & ~(15U << 15)) | ((nss - 1) << 15);
	return 0;
}

#endif

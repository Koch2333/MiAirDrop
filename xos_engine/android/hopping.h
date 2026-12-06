/* SPDX-License-Identifier: GPL-3.0-or-later */
/* AWDL channel schedule in the WLAN firmware (see hopping.c). */
#ifndef XOS_HOPPING_H
#define XOS_HOPPING_H

#include <stdbool.h>
#include <stdint.h>

#include "state.h"

/* Research aid (debug.miairdrop.xos_hoplog=1): logs the firmware channel status. */
extern bool hopping_log;
extern int hopping_test;

/* Before start: whether the Wi-Fi STA needs the radio on another channel. */
bool hopping_wanted(int wlan_ifindex, uint32_t awdl_freq);
/* Firmware channel hopping was turned on for this session. */
void hopping_enable(void);
/* Every AWDL slot: keeps the firmware schedule and our channel sequence in step. */
void hopping_tick(struct awdl_state *state, uint64_t now);

#endif

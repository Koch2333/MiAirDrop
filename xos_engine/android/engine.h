/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * AWDL engine entry points for xos_bridge. Same contract as the stock
 * library's domestic_xos_start / domestic_xoscomm_stop / _get_status:
 * start creates wonder0 and xos0 and runs the AWDL event loop on its own
 * thread; stop tears both down.
 */
#ifndef XOS_ENGINE_H
#define XOS_ENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

/* @channel: 6, 44 or 149. Returns 0 on success (also when already running). */
int xos_engine_start(int channel);
int xos_engine_stop(void);
const char *xos_engine_status(void);

#ifdef __cplusplus
}
#endif

#endif

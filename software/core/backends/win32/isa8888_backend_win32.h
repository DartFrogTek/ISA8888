/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_BACKEND_WIN32_H
#define ISA8888_BACKEND_WIN32_H
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Open \\.\IT8888VDMA and fill `be`.  Returns 0 on success; on failure `err`
   (if not NULL) receives a short reason.  Not available off Windows (-1). */
int isa8888_win32_open(isa8888_backend *be, char *err, size_t errlen);
/* As isa8888_win32_open, but no IT8888 config cycle ever (no GET_INFO, no
   DDMA, isa8888_win32_cfg_read refused): card = ne2k, where a config cycle
   after NE2000 port I/O froze the PC twice (2026-12-14). */
int isa8888_win32_open_no_config(isa8888_backend *be, char *err, size_t errlen);
void isa8888_win32_close(isa8888_backend *be);
/* Times the watchdog had to finish a transfer the emulator left armed. */
uint32_t isa8888_win32_watchdog_count(const isa8888_backend *be);
/* One IT8888 config dword read through the driver (which does its settle
   read first).  0 = ok. */
int isa8888_win32_cfg_read(const isa8888_backend *be, uint16_t off, uint32_t *val);
/* Rule 6 (SB): after a card write, read this host port before any IOCTL that
   makes the driver do a config cycle or a DDMA-window access (watchdog and
   close finishes included), and once at close.  0 = off (GUS, the default). */
void isa8888_win32_set_guard(isa8888_backend *be, uint16_t host_port);
/* Guard reads done by the backend itself; *blocks = guard reads that failed or
   took 20 ms or more (after one, every IOCTL is refused). */
uint32_t isa8888_win32_guard_count(const isa8888_backend *be, uint32_t *blocks);
/* SB session ring (2026-12-14): 0 (default) = the proven arm path on every
   driver: DDMA_ARM masked, one throw-away config read, the 8237 mode write
   (base+0Bh, bit 4 added), DDMA_START.  1 = the driver's auto-init flag
   (feature 08h) when the driver has it; never run on the card yet. */
void isa8888_win32_set_ring_via_driver(isa8888_backend *be, int on);
/* The driver's own rule 6 / timing counters as one line (Part E, GET_SAFETY,
   no bus cycle).  0 = filled, -1 = an older driver. */
int isa8888_win32_driver_safety(const isa8888_backend *be, char *buf, size_t n);
/* The driver's version and IOCTL contract as one line, as checked at open
   (open refuses a driver whose contract does not match this build).
   0 = filled, -1 = not open / not Windows. */
int isa8888_win32_driver_version(const isa8888_backend *be, char *buf, size_t n);
/* The driver's high alias block (IOCTL_IT8888_ALIAS query, 2026-12-18): the
   4 KB of host I/O that reaches the ISA bus, set by it8888ctl init from the
   slot's root bus.  A driver without IT8888_FEATURE_ALIAS gives 8000h.
   0 = filled, -1 = not open / not Windows / the query failed. */
int isa8888_win32_alias(const isa8888_backend *be, uint16_t *alias);

#ifdef __cplusplus
}
#endif
#endif

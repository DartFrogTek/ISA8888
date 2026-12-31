/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_BACKEND_WIN32_H
#define ISA8888_BACKEND_WIN32_H
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Several IT8888 cards (2026-12-23).  A card is picked by a selector, from the
   environment variable IT8888_CARD (isa8888_win32_open) or given:
     1 2 ...          the driver's number (can change when a card moves)
     28.3 or 0:28.3   its PCIe root port: the slot
     asm1083 it8893   the PCIe-to-PCI bridge above it
   Empty or NULL: the only card.  With more than one card that is an error, so
   no program ever picks the wrong one by itself. */
#define ISA8888_CARDS_MAX 8
typedef struct isa8888_card_id {
  unsigned number;                        /* 1.. */
  int have_root, have_bridge;             /* the driver knew it */
  unsigned bus, dev, fn;                  /* the IT8888 */
  unsigned root_bus, root_dev, root_fn;
  unsigned bridge_vendor, bridge_device;
  unsigned alias, channels;               /* its port block and DMA channel mask */
} isa8888_card_id;
/* 1 = the selector names this card */
static __inline int isa8888_card_match(const char *sel, const isa8888_card_id *c) {
  static const struct { const char *name; unsigned ven, dev; } br[4] = {
    {"asm1083", 0x1B21, 0x1080}, {"asm1085", 0x1B21, 0x1080}, {"it8893", 0x1283, 0x8893}, {"it8892", 0x1283, 0x8892}};
  unsigned v[3] = {0, 0, 0}, n = 0, i, colon = 0;
  const char *p;
  for (i = 0; i < 4; ++i) {
    unsigned k = 0;
    while (br[i].name[k] && (sel[k] | 0x20) == br[i].name[k]) ++k;
    if (!br[i].name[k] && !sel[k]) return c->have_bridge && c->bridge_vendor == br[i].ven && c->bridge_device == br[i].dev;
  }
  for (p = sel; ; ++n) {                  /* [bus:]device.function, or a number */
    if (n == 3 || *p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9' && v[n] < 1000) v[n] = v[n] * 10 + (unsigned)(*p++ - '0');
    if (!*p) break;
    if (*p == ':' && n == 0) colon = 1;
    else if (*p != '.' || n != colon) return 0;
    ++p;
  }
  if (n == 0) return v[0] == c->number;
  if (n != colon + 1) return 0;
  return c->have_root && (!colon || v[0] == c->root_bus) && v[n - 1] == c->root_dev && v[n] == c->root_fn;
}
/* The cards the driver runs (no bus cycle): count, at most max filled. */
int isa8888_win32_cards(isa8888_card_id *out, int max);
/* Opens the picked card's device; *handle is a Windows HANDLE.  0 = open;
   -1 = no device, 1 = the selector names none or more than one of them. */
int isa8888_win32_open_card(const char *selector, void **handle, isa8888_card_id *id, char *err, size_t errlen);

/* Open the it8888vdma device of the card IT8888_CARD names (\\.\IT8888VDMA
   when there is one card) and fill `be`.  Returns 0 on success; on failure `err`
   (if not NULL) receives a short reason.  Not available off Windows (-1). */
int isa8888_win32_open(isa8888_backend *be, char *err, size_t errlen);
/* As isa8888_win32_open, but no IT8888 config cycle ever (no GET_INFO, no
   DDMA, isa8888_win32_cfg_read refused): card = ne2k, where a config cycle
   after NE2000 port I/O froze the PC twice (2026-12-14). */
int isa8888_win32_open_no_config(isa8888_backend *be, char *err, size_t errlen);
/* The same two with the card named by the caller (2026-12-23: two cards in one
   DOSBox-X, so one environment variable is not enough).  selector NULL or
   empty: IT8888_CARD, as above. */
int isa8888_win32_open_named(isa8888_backend *be, const char *selector, int no_config, char *err, size_t errlen);
/* Which card a selector (NULL or empty: IT8888_CARD) means, without keeping it
   open and with no bus cycle.  Returns as isa8888_win32_open_card. */
/* For a thread that times its card accesses while another one keeps a CPU busy:
   raise the calling thread's priority, so a preempted access is not taken for a
   slow card. */
void isa8888_win32_thread_high(void);
int isa8888_win32_find_card(const char *selector, isa8888_card_id *id, char *err, size_t errlen);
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
/* The ISA memory that is open, first and last address; 0 = none.  A0000h-FFFFFh,
   or less after `it8888ctl mem-open low`. */
int isa8888_win32_mem_range(const isa8888_backend *be, uint32_t *first, uint32_t *last);
int isa8888_win32_alias(const isa8888_backend *be, uint16_t *alias);
/* A real interrupt from the card, for a guest's own card driver (contract 7,
   IT8888_IRQ_GENERIC).  The driver never touches the card for it, so it goes
   with DMA and with card = ne2k's no-config rule.  Needs `it8888ctl irq on`.
   open connects it (0 = connected, else -1 and `err` says why).  wait: 1 = the
   card asked and its line is off now, 0 = not within ms, -1 = the driver does
   not answer.  resume: the guest has served the card, the line comes on again.
   wait and resume have a handle of their own: one thread for the two, any
   thread but the one that is in a card access.  close: after that thread has
   ended, before isa8888_win32_close. */
typedef struct isa8888_win32_irq isa8888_win32_irq;
int isa8888_win32_irq_open(isa8888_backend *be, isa8888_win32_irq **irq, unsigned *number, char *err, size_t errlen);
int isa8888_win32_irq_wait(isa8888_win32_irq *irq, unsigned ms);
int isa8888_win32_irq_resume(isa8888_win32_irq *irq);
/* late: the line waited 2 s or more for resume. */
int isa8888_win32_irq_count(isa8888_win32_irq *irq, uint32_t *count, uint32_t *late);
void isa8888_win32_irq_close(isa8888_backend *be, isa8888_win32_irq *irq);

#ifdef __cplusplus
}
#endif
#endif

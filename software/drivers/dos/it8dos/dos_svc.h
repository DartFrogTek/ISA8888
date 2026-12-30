#ifndef DOS_SVC_H
#define DOS_SVC_H

/* What dos_svc.c gives the other commands: the PCI path, the DOS platform and
   the service on it.  One service at a time. */
#include "dos_it8888.h"
#include "../../../core/include/isa8888/service_hw.h"
#include "../../../core/include/isa8888/pci_path.h"

typedef struct dos_path {
  IT8_PCI_DEV it8888;
  IT8_PCI_DEV up[ISA8888_PATH_MAX]; /* the bridges above it: 0 = on the root bus */
  unsigned n_up;
  int asm108x;          /* the last bridge is an ASMedia ASM1083/1085 */
} dos_path;

int it8_path_find(dos_path *p);                    /* 0 = no IT8888 */
u32 it8_path_cfg(const dos_path *p, u8 off, u32 v); /* an IT8888 window value as this path needs it */
int it8_bridge_ok(const IT8_PCI_DEV *d, int print, const char *name);
int it8_bridge_apply(const IT8_PCI_DEV *d);        /* 1 = done */

int it8_buf_alloc(void);                           /* the DMA buffer; 1 = there */
/* Microsecond clock on (PIT mode 2), service open.  0 or ISA8888_SVC_*. */
int it8_svc_begin(const dos_path *p, const isa8888_svc_opts *o, isa8888_svc **s, isa8888_backend **b);
/* Service closed, buffer freed, PIT back.  May be called at any time. */
void it8_svc_end(void);
int it8_clock_check(u32 *us);                      /* 4 BIOS ticks in us; 0 = good */

/* dos_cards.c */
int it8_cmd_cards(int argc, char **argv);          /* setup, cards, test */
int it8_cmd_mode(int argc, char **argv);           /* another mode for a PicoGUS */
int it8_cmd_reboot(void);                          /* the PC starts again */

#endif

/* SPDX-License-Identifier: MIT */
/* it8888ctl's door to the core (it8888ctl_core.c). */
#ifndef IT8888CTL_CORE_H
#define IT8888CTL_CORE_H
#include <stddef.h>
#include "../../../../../../core/cards/isa8888_floppy.h"
#include "../../../../../../core/backends/win32/isa8888_backend_win32.h"   /* isa8888_card_id, isa8888_win32_open_card */

/* The service contract the floppy engine runs on: the it8888vdma driver (a
   handle of its own), or the simulated FDC in it8888ctl_fake.  0 = open. */
int ctl_core_open(isa8888_backend *be, char *err, size_t errlen);
void ctl_core_close(isa8888_backend *be);
const char *ctl_core_kind(void);
#endif

/* SPDX-License-Identifier: MIT */
/* The core code it8888ctl runs on, compiled as its own translation unit so
   the core's static helpers never meet it8888ctl.c's names:

     software/core/cards/isa8888_floppy.c   the floppy engine (fdc-read,
                                            fdc-image, fdc-write-test,
                                            fdc-write-image)
     software/core/backends/win32/...       the service contract on the
                                            it8888vdma driver (a second
                                            handle: it8888ctl's own handle
                                            only made hardware-free calls,
                                            so the backend becomes the owner)

   it8888ctl_fake (IT8888CTL_FAKE) gets the simulated FDC instead
   (core/backends/sim/isa8888_fdc_sim.c): no driver, no device name.  Its
   disk is IT8888_FAKE_FDC_IMAGE (a raw 360K/320K/1.2M image) or a blank
   360K disk; IT8888_FAKE_FDC_PROTECT=1 covers the notch;
   IT8888_FAKE_FDC_SLOW_AT=N makes port access N take 25 ms (the slow stop).

   core/fdc/fdc.c is compiled into it8888ctl.c, not here. */
#include "it8888ctl_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../../../../core/cards/isa8888_floppy.c"

#ifdef IT8888CTL_FAKE
#include "../../../../../../core/backends/sim/isa8888_fdc_sim.c"

int ctl_core_open(isa8888_backend *be, char *err, size_t errlen)
{
  isa8888_fdc_sim_opts o;
  static uint8_t blank[368640];
  const char *img = getenv("IT8888_FAKE_FDC_IMAGE");
  const char *wp = getenv("IT8888_FAKE_FDC_PROTECT");
  const char *slow = getenv("IT8888_FAKE_FDC_SLOW_AT");
  memset(&o, 0, sizeof(o));
  if (img && img[0]) {
    o.image = img;
  } else {
    o.data = blank;
    o.data_len = sizeof(blank);
  }
  o.write_protect = wp && wp[0] == '1';
  o.slow_at = slow ? (uint32_t)strtoul(slow, NULL, 0) : 0u;
  return isa8888_fdc_sim_open(be, &o, err, errlen);
}

void ctl_core_close(isa8888_backend *be) { isa8888_fdc_sim_close(be); }
const char *ctl_core_kind(void) { return "simulated FDC (it8888ctl_fake: no driver)"; }

#else
#include "../../../../../../core/backends/win32/isa8888_backend_win32.c"

int ctl_core_open(isa8888_backend *be, char *err, size_t errlen) { return isa8888_win32_open(be, err, errlen); }
void ctl_core_close(isa8888_backend *be) { isa8888_win32_close(be); }
const char *ctl_core_kind(void) { return "it8888vdma (core win32 backend)"; }
#endif

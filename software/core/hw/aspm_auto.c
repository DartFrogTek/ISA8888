/* SPDX-License-Identifier: MIT */
/*
 * Automatic ASPM: see include/isa8888/aspm_auto.h.
 */
#include "../include/isa8888/aspm_auto.h"

int isa8888_aspm_times_ok(uint32_t busy_ms, uint32_t idle_ms)
{
  return busy_ms <= ISA8888_ASPM_BUSY_MS_MAX &&
         idle_ms >= ISA8888_ASPM_IDLE_MS_MIN && idle_ms <= ISA8888_ASPM_IDLE_MS_MAX;
}

void isa8888_aspm_enable(isa8888_aspm_auto *a, uint32_t busy_ms, uint32_t idle_ms,
                         int is_off, uint32_t now)
{
  a->enabled = 1;
  a->failed = 0;
  a->held = is_off ? 1 : 0;
  a->burst = 1;
  a->busy_ms = busy_ms;
  a->idle_ms = idle_ms;
  a->start = now;
  a->last = now;
}

void isa8888_aspm_disable(isa8888_aspm_auto *a)
{
  a->enabled = 0;
}

int isa8888_aspm_active(const isa8888_aspm_auto *a)
{
  return a->enabled || a->held;
}

static void count_wait(isa8888_aspm_auto *a, unsigned block)
{
  if (block & ISA8888_ASPM_BLOCK_STOP)
    a->wait_stop++;
  else if (block & ISA8888_ASPM_BLOCK_DMA)
    a->wait_dma++;
  else if (block & ISA8888_ASPM_BLOCK_WRITE)
    a->wait_write++;
  else
    a->wait_gap++;
}

int isa8888_aspm_use(isa8888_aspm_auto *a, uint32_t now, unsigned block)
{
  if (!a->burst) {
    a->burst = 1;
    a->start = now;
  }
  a->last = now;
  if (!a->enabled || a->held || (uint32_t)(now - a->start) < a->busy_ms)
    return 0;
  if (block) {
    count_wait(a, block);
    return 0;
  }
  return 1;
}

void isa8888_aspm_used(isa8888_aspm_auto *a, uint32_t now)
{
  a->last = now;
}

int isa8888_aspm_tick(isa8888_aspm_auto *a, uint32_t now, int in_use, unsigned block,
                      uint32_t *next_ms)
{
  uint32_t quiet = a->enabled ? a->idle_ms : 0;   /* disabled: put it back at once */
  *next_ms = 0;
  if (!a->burst && !a->held)
    return 0;
  if (in_use || (block & ISA8888_ASPM_BLOCK_DMA)) {
    a->last = now;
    *next_ms = quiet > ISA8888_ASPM_RETRY_MS ? quiet : ISA8888_ASPM_RETRY_MS;
    return 0;
  }
  if ((uint32_t)(now - a->last) < quiet) {
    *next_ms = quiet - (uint32_t)(now - a->last);
    return 0;
  }
  a->burst = 0;
  if (!a->held)
    return 0;
  if (block) {
    count_wait(a, block);
    /* only a use of the card ends a pending write or a stop; the gap ends by itself */
    if (!(block & (ISA8888_ASPM_BLOCK_WRITE | ISA8888_ASPM_BLOCK_STOP)))
      *next_ms = ISA8888_ASPM_RETRY_MS;
    return 0;
  }
  return 1;
}

void isa8888_aspm_did_off(isa8888_aspm_auto *a, int ok)
{
  a->held = ok ? 1 : 0;
  if (!ok) {
    a->enabled = 0;
    a->failed = 1;
  }
}

void isa8888_aspm_did_on(isa8888_aspm_auto *a, int ok)
{
  a->held = 0;
  if (!ok) {
    a->enabled = 0;
    a->failed = 1;
  }
}

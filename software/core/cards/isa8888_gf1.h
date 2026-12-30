/* SPDX-License-Identifier: MIT */
/*
 * isa8888_gf1 - the Gravis Ultrasound GF1 (and PicoGUS in GUS mode) through
 * the service contract (isa8888_backend), for tools that drive the card
 * themselves: it8888ctl's gus-* commands and it8dos gusup.  The DOSBox-X
 * bridge (isa8888_bridge.c) passes the guest's own GF1 accesses through and
 * uses only the register layout and address packing from here.
 *
 * `base` is the card's base port as the bus sees it (8240h for 240h in the
 * alias block).  Every register write is byte by byte: the GF1 executes a
 * 16-bit register write on the high byte (base+105h); a byte to 104h alone
 * only latches.
 *
 * DRAM address (reg 43h = A15:0, reg 44h high byte = A23:16, low byte 0):
 * the layout confirmed on the PicoGUS by gus-dram-hiaddr-mode-sweep-safe
 * (2026-11) and used by the bridge.  The data port does not auto-increment
 * through the bridge, so block reads and fills set the address for every
 * byte.
 *
 * Functions return 0 on success, nonzero when a port access failed (the
 * backend's own code).
 */
#ifndef ISA8888_GF1_H
#define ISA8888_GF1_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ports, from the card base */
#define ISA8888_GF1_MIXER    0x000u
#define ISA8888_GF1_IRQSTAT  0x006u
#define ISA8888_GF1_VOICE    0x102u /* voice select */
#define ISA8888_GF1_REGSEL   0x103u
#define ISA8888_GF1_DATALO   0x104u
#define ISA8888_GF1_DATAHI   0x105u
#define ISA8888_GF1_DRAMIO   0x107u

/* global registers */
#define ISA8888_GF1_REG_DMA_CTRL  0x41u /* bit 0 start, bit 6 read: TC (IRQ pending) */
#define ISA8888_GF1_REG_DMA_ADDR  0x42u /* DRAM address >> 4 */
#define ISA8888_GF1_REG_DRAM_LO   0x43u
#define ISA8888_GF1_REG_DRAM_HI   0x44u
#define ISA8888_GF1_REG_RESET     0x4Cu
#define ISA8888_GF1_REG_ACTIVE    0x0Eu /* active voices - 1 (| C0h) */
#define ISA8888_GF1_DMA_TC        0x40u

/* voice registers (write numbers; reads are | 80h) */
#define ISA8888_GF1_V_CTRL        0x00u
#define ISA8888_GF1_V_FREQ        0x01u
#define ISA8888_GF1_V_START_HI    0x02u
#define ISA8888_GF1_V_START_LO    0x03u
#define ISA8888_GF1_V_END_HI      0x04u
#define ISA8888_GF1_V_END_LO      0x05u
#define ISA8888_GF1_V_VOLUME      0x09u
#define ISA8888_GF1_V_CUR_HI      0x0Au
#define ISA8888_GF1_V_CUR_LO      0x0Bu
#define ISA8888_GF1_V_PAN         0x0Cu
#define ISA8888_GF1_V_VOL_CTRL    0x0Du
#define ISA8888_GF1_V_STOPPED     0x03u /* voice control: stop + stopped */

/* A voice address register pair (high word bits 12-0 = address 19-7, low
   word bits 15-9 = address 6-0) and back. */
uint32_t isa8888_gf1_voice_addr(uint16_t hi, uint16_t lo);
uint16_t isa8888_gf1_voice_addr_hi(uint32_t addr);
uint16_t isa8888_gf1_voice_addr_lo(uint32_t addr);

int isa8888_gf1_select(const isa8888_backend *be, uint16_t base, uint8_t reg);
int isa8888_gf1_voice(const isa8888_backend *be, uint16_t base, uint8_t voice);
/* select reg, then 104h = low byte, 105h = high byte */
int isa8888_gf1_write16(const isa8888_backend *be, uint16_t base, uint8_t reg, uint16_t v);
/* select reg, then 105h = v (the byte-wide global registers) */
int isa8888_gf1_write8(const isa8888_backend *be, uint16_t base, uint8_t reg, uint8_t v);
/* select reg, then read 105h */
int isa8888_gf1_read8(const isa8888_backend *be, uint16_t base, uint8_t reg, uint8_t *v);
/* select reg, then read 104h and 105h */
int isa8888_gf1_read16(const isa8888_backend *be, uint16_t base, uint8_t reg, uint16_t *v);
/* the register already selected: read 104h, 105h */
int isa8888_gf1_read_lo(const isa8888_backend *be, uint16_t base, uint8_t *v);
int isa8888_gf1_read_hi(const isa8888_backend *be, uint16_t base, uint8_t *v);

int isa8888_gf1_dram_addr(const isa8888_backend *be, uint16_t base, uint32_t addr);
int isa8888_gf1_poke(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t v);
int isa8888_gf1_peek(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t *v);
/* Before any DMA: do the ports 34xh and the card's memory answer?  Takes the GF1 out of
   reset with its DAC and interrupts off and clears its DMA control; writes DRAM 100h.
   0 = yes, 1 = the memory does not, 2 = no register does: another card (a SCSI card at
   340h) or nothing has these ports, -1 = an access failed.  seen: registers 4Ch and 41h,
   then what came back for 55h and AAh. */
int isa8888_gf1_check(const isa8888_backend *be, uint16_t base, uint8_t seen[4]);
int isa8888_gf1_dram_fill(const isa8888_backend *be, uint16_t base, uint32_t addr, uint32_t n, uint8_t v);
int isa8888_gf1_dram_read(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t *out, uint32_t n);
int isa8888_gf1_dram_write(const isa8888_backend *be, uint16_t base, uint32_t addr, const uint8_t *in, uint32_t n);

/* A voice address register pair packed into one value, for code with no
   function calls to spare (the bridge's voice watch). */
#define ISA8888_GF1_VOICE_ADDR(hi, lo) \
  ((((uint32_t)(hi) & 0x1FFFu) << 7) | (((uint32_t)(lo) >> 9) & 0x7Fu))

/* Stop voice v (control and volume ramp control = 03h). */
int isa8888_gf1_voice_stop(const isa8888_backend *be, uint16_t base, uint8_t voice);

/* PicoGUS control port (ctrl = its base, e.g. 1D0h in the alias block):
   CCh then the command at ctrl selects; data at ctrl+2. */
int isa8888_pgus_select(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd);
int isa8888_pgus_write8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t v);
int isa8888_pgus_read8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t *v);

/* One DMA upload of `bytes` from host buffer offset 0 to DRAM `dram`
   (16-byte aligned) on channel `ch`, the sequence of the bridge's
   gus_run_transfer and it8dos gusup:
     ddma_arm_start (watchdog deadline: the expected time + timeout + 1 s),
     kick (42h = dram >> 4, 41h = ctrl), stay off the bus for the time the
     transfer takes at `rate` bytes/s, then read 41h every 1 ms until bit 6
     (TC), finish at once.  A 41h read of 20 ms or more stops the polling
     (slow).  Without TC, 41h = 00h stops the GF1's DMA after the finish.
   `poll` (may be NULL) runs between reads: 0 = go on, 1 = the channel was
   finished by someone else (a watchdog) and the IT8888 answered, 2 = the
   same and it did not; either ends the wait with no finish of our own. */
typedef struct isa8888_gf1_upload {
  int tc, slow, gone;           /* TC seen; a slow 41h read; IT8888 gone after the finish */
  int finished_elsewhere;       /* poll() said the channel was already finished */
  uint32_t polls, first_ms;
  uint64_t kick_us, tc_us, finish_us;
  uint8_t ctrl;                 /* the last 41h read */
} isa8888_gf1_upload;

/* 0 = the sequence ran (look at r->tc); 1 = the arm failed (nothing kicked);
   2 = the kick failed (the channel was finished). */
int isa8888_gf1_ddma_upload(const isa8888_backend *be, uint16_t base, unsigned ch, uint32_t dram,
                            uint32_t bytes, uint8_t ctrl, uint32_t rate, uint32_t timeout_ms,
                            int (*poll)(void *pctx), void *pctx, isa8888_gf1_upload *r);

#ifdef __cplusplus
}
#endif

#endif

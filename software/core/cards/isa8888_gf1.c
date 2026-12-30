/* SPDX-License-Identifier: MIT */
/* isa8888_gf1 - see isa8888_gf1.h. */
#include "isa8888_gf1.h"

#define W(port, v) be->port_write(be->ctx, (uint16_t)(port), (uint8_t)(v))
#define R(port, p) be->port_read(be->ctx, (uint16_t)(port), (p))

uint32_t isa8888_gf1_voice_addr(uint16_t hi, uint16_t lo) { return ISA8888_GF1_VOICE_ADDR(hi, lo); }
uint16_t isa8888_gf1_voice_addr_hi(uint32_t addr) { return (uint16_t)((addr >> 7) & 0x1FFFu); }
uint16_t isa8888_gf1_voice_addr_lo(uint32_t addr) { return (uint16_t)((addr & 0x7Fu) << 9); }

int isa8888_gf1_select(const isa8888_backend *be, uint16_t base, uint8_t reg) {
  return W(base + ISA8888_GF1_REGSEL, reg);
}
int isa8888_gf1_voice(const isa8888_backend *be, uint16_t base, uint8_t voice) {
  return W(base + ISA8888_GF1_VOICE, voice);
}
int isa8888_gf1_write16(const isa8888_backend *be, uint16_t base, uint8_t reg, uint16_t v) {
  int e;
  if ((e = W(base + ISA8888_GF1_REGSEL, reg)) != 0) return e;
  if ((e = W(base + ISA8888_GF1_DATALO, v & 0xFFu)) != 0) return e;
  return W(base + ISA8888_GF1_DATAHI, v >> 8);
}
int isa8888_gf1_write8(const isa8888_backend *be, uint16_t base, uint8_t reg, uint8_t v) {
  int e;
  if ((e = W(base + ISA8888_GF1_REGSEL, reg)) != 0) return e;
  return W(base + ISA8888_GF1_DATAHI, v);
}
int isa8888_gf1_read_lo(const isa8888_backend *be, uint16_t base, uint8_t *v) {
  return R(base + ISA8888_GF1_DATALO, v);
}
int isa8888_gf1_read_hi(const isa8888_backend *be, uint16_t base, uint8_t *v) {
  return R(base + ISA8888_GF1_DATAHI, v);
}
int isa8888_gf1_read8(const isa8888_backend *be, uint16_t base, uint8_t reg, uint8_t *v) {
  int e;
  if ((e = W(base + ISA8888_GF1_REGSEL, reg)) != 0) return e;
  return R(base + ISA8888_GF1_DATAHI, v);
}
int isa8888_gf1_read16(const isa8888_backend *be, uint16_t base, uint8_t reg, uint16_t *v) {
  uint8_t lo = 0, hi = 0;
  int e;
  if ((e = W(base + ISA8888_GF1_REGSEL, reg)) != 0) return e;
  if ((e = R(base + ISA8888_GF1_DATALO, &lo)) != 0) return e;
  if ((e = R(base + ISA8888_GF1_DATAHI, &hi)) != 0) return e;
  *v = (uint16_t)(lo | ((uint16_t)hi << 8));
  return 0;
}

int isa8888_gf1_dram_addr(const isa8888_backend *be, uint16_t base, uint32_t addr) {
  int e;
  if ((e = isa8888_gf1_write16(be, base, ISA8888_GF1_REG_DRAM_LO, (uint16_t)addr)) != 0) return e;
  return isa8888_gf1_write16(be, base, ISA8888_GF1_REG_DRAM_HI, (uint16_t)(((addr >> 16) & 0xFFu) << 8));
}
int isa8888_gf1_poke(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t v) {
  int e;
  if ((e = isa8888_gf1_dram_addr(be, base, addr)) != 0) return e;
  return W(base + ISA8888_GF1_DRAMIO, v);
}
int isa8888_gf1_peek(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t *v) {
  int e;
  if ((e = isa8888_gf1_dram_addr(be, base, addr)) != 0) return e;
  return R(base + ISA8888_GF1_DRAMIO, v);
}
int isa8888_gf1_check(const isa8888_backend *be, uint16_t base, uint8_t seen[4]) {
  seen[0] = seen[1] = seen[2] = seen[3] = 0;
  if (isa8888_gf1_write8(be, base, ISA8888_GF1_REG_RESET, 0x01) != 0) return -1;
  if (isa8888_gf1_read8(be, base, ISA8888_GF1_REG_RESET, &seen[0]) != 0) return -1;
  if (isa8888_gf1_write8(be, base, ISA8888_GF1_REG_DMA_CTRL, 0) != 0) return -1;
  if (isa8888_gf1_read8(be, base, ISA8888_GF1_REG_DMA_CTRL, &seen[1]) != 0) return -1;
  if (isa8888_gf1_poke(be, base, 0x100, 0x55) != 0) return -1;
  if (isa8888_gf1_peek(be, base, 0x100, &seen[2]) != 0) return -1;
  if (isa8888_gf1_poke(be, base, 0x100, 0xAA) != 0) return -1;
  if (isa8888_gf1_peek(be, base, 0x100, &seen[3]) != 0) return -1;
  if (seen[2] == 0x55 && seen[3] == 0xAA) return 0;
  return seen[0] == 0xFF && seen[1] == 0xFF ? 2 : 1;
}
int isa8888_gf1_dram_fill(const isa8888_backend *be, uint16_t base, uint32_t addr, uint32_t n, uint8_t v) {
  uint32_t i;
  int e;
  for (i = 0; i < n; ++i)
    if ((e = isa8888_gf1_poke(be, base, addr + i, v)) != 0) return e;
  return 0;
}
int isa8888_gf1_dram_read(const isa8888_backend *be, uint16_t base, uint32_t addr, uint8_t *out, uint32_t n) {
  uint32_t i;
  int e;
  for (i = 0; i < n; ++i)
    if ((e = isa8888_gf1_peek(be, base, addr + i, &out[i])) != 0) return e;
  return 0;
}
int isa8888_gf1_dram_write(const isa8888_backend *be, uint16_t base, uint32_t addr, const uint8_t *in, uint32_t n) {
  uint32_t i;
  int e;
  for (i = 0; i < n; ++i)
    if ((e = isa8888_gf1_poke(be, base, addr + i, in[i])) != 0) return e;
  return 0;
}

/* the order of the bridge's gus_silence */
int isa8888_gf1_voice_stop(const isa8888_backend *be, uint16_t base, uint8_t voice) {
  int e;
  if ((e = isa8888_gf1_voice(be, base, voice)) != 0) return e;
  if ((e = isa8888_gf1_write8(be, base, ISA8888_GF1_V_CTRL, ISA8888_GF1_V_STOPPED)) != 0) return e;
  return isa8888_gf1_write8(be, base, ISA8888_GF1_V_VOL_CTRL, ISA8888_GF1_V_STOPPED);
}

int isa8888_pgus_select(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd) {
  int e;
  if ((e = W(ctrl, 0xCCu)) != 0) return e;
  return W(ctrl, cmd);
}
int isa8888_pgus_write8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t v) {
  int e;
  if ((e = isa8888_pgus_select(be, ctrl, cmd)) != 0) return e;
  return W(ctrl + 2u, v);
}
int isa8888_pgus_read8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t *v) {
  int e;
  if ((e = isa8888_pgus_select(be, ctrl, cmd)) != 0) return e;
  return R(ctrl + 2u, v);
}

int isa8888_gf1_ddma_upload(const isa8888_backend *be, uint16_t base, unsigned ch, uint32_t dram,
                            uint32_t bytes, uint8_t ctrl, uint32_t rate, uint32_t timeout_ms,
                            int (*poll)(void *pctx), void *pctx, isa8888_gf1_upload *r) {
  uint32_t expect_ms = rate ? (uint32_t)(((uint64_t)bytes * 1000u) / rate) : 0;
  uint64_t now;
  r->tc = r->slow = r->gone = r->finished_elsewhere = 0;
  r->polls = 0;
  r->kick_us = r->tc_us = r->finish_us = 0;
  r->ctrl = 0;
  r->first_ms = expect_ms ? expect_ms : 1;
  now = be->now_us(be->ctx);
  if (be->ddma_arm_start(be->ctx, ch, bytes,
                         now + ((uint64_t)expect_ms + 1u + timeout_ms + 1000u) * 1000u))
    return 1;
  if (W(base + ISA8888_GF1_REGSEL, ISA8888_GF1_REG_DMA_ADDR) ||
      W(base + ISA8888_GF1_DATALO, dram >> 4) || W(base + ISA8888_GF1_DATAHI, dram >> 12) ||
      W(base + ISA8888_GF1_REGSEL, ISA8888_GF1_REG_DMA_CTRL) ||
      W(base + ISA8888_GF1_DATAHI, ctrl)) {
    be->ddma_finish(be->ctx, &r->gone);
    r->finish_us = be->now_us(be->ctx);
    return 2;
  }
  r->kick_us = be->now_us(be->ctx);
  be->sleep_ms(be->ctx, r->first_ms);
  for (;;) {
    uint64_t t_rd = be->now_us(be->ctx);
    uint8_t c = 0;
    int e = R(base + ISA8888_GF1_DATAHI, &c), p;
    r->polls++;
    r->ctrl = c;
    if (e || be->now_us(be->ctx) - t_rd >= 20000u) {
      r->slow = 1;
      break;
    }
    if (c & ISA8888_GF1_DMA_TC) {
      r->tc = 1;
      r->tc_us = be->now_us(be->ctx);
      break;
    }
    if (be->now_us(be->ctx) - r->kick_us >= (uint64_t)timeout_ms * 1000u)
      break;
    if (poll && (p = poll(pctx)) != 0) {
      r->finished_elsewhere = 1;
      r->gone = p == 2;
      break;
    }
    be->sleep_ms(be->ctx, 1);
  }
  if (!r->finished_elsewhere)
    be->ddma_finish(be->ctx, &r->gone);
  r->finish_us = be->now_us(be->ctx);
  if (!r->tc && !r->gone)
    W(base + ISA8888_GF1_DATAHI, 0x00); /* 41h still selected: stop the GF1 DMA, drop DREQ */
  return 0;
}

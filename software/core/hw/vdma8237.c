/* SPDX-License-Identifier: MIT */
/*
 * vdma8237 - shadow of the two 8237 DMA controllers.  See
 * include/isa8888/vdma8237.h.
 *
 * One copy for every platform.  It replaces the copies that were in the
 * Windows driver (it8888vdma driver/vdma8237.c) and the DOS tool
 * (it8dos dos_vdma.c).  The decode is the driver's, with its 2026-12-14 fix
 * for the 16-bit controller (IT8888_SAFE_VDMA16_FIX): 4 ports a channel at
 * C0h-CFh, control registers at D0h-DEh.  The DOS copy still had the old
 * decode, which dropped channel 5 and 7 address/count writes.
 */
#include "../include/isa8888/vdma8237.h"

static uint8_t *page_reg(isa8888_vdma *s, uint16_t port)
{
  switch (port) {
  case 0x87: return &s->ch[0].page;
  case 0x83: return &s->ch[1].page;
  case 0x81: return &s->ch[2].page;
  case 0x82: return &s->ch[3].page;
  case 0x8B: return &s->ch[5].page;
  case 0x89: return &s->ch[6].page;
  case 0x8A: return &s->ch[7].page;
  default:   return 0;
  }
}

/* Low byte on the first write after a flip-flop clear, high byte (and the
   current register reloaded from the base one) on the second. */
static void write_pair(uint16_t *base, uint16_t *cur, uint8_t *flipflop, uint8_t value)
{
  if (!*flipflop) {
    *base = (uint16_t)((*base & 0xFF00u) | value);
  } else {
    *base = (uint16_t)((*base & 0x00FFu) | ((unsigned)value << 8));
    *cur = *base;
  }
  *flipflop ^= 1u;
}

void isa8888_vdma_reset(isa8888_vdma *s)
{
  unsigned i;
  uint8_t *p = (uint8_t *)s;
  for (i = 0; i < sizeof(*s); ++i)
    p[i] = 0;
  for (i = 0; i < 8; ++i)
    s->ch[i].masked = 1;
  s->mask0 = 0x0F;
  s->mask1 = 0x0E; /* channel 4 is the cascade: left unmasked, never a request */
}

static int out_8bit(isa8888_vdma *s, uint16_t port, uint8_t value)
{
  unsigned i, c;
  if (port <= 0x07) {
    c = port / 2u;
    if (port & 1u)
      write_pair(&s->ch[c].base_count, &s->ch[c].cur_count, &s->flipflop0, value);
    else
      write_pair(&s->ch[c].base_addr, &s->ch[c].cur_addr, &s->flipflop0, value);
    return ISA8888_VDMA_OK;
  }
  switch (port) {
  case 0x0A: /* single mask */
    c = value & 3u;
    s->ch[c].masked = (value & 4u) ? 1u : 0u;
    if (s->ch[c].masked)
      s->mask0 |= (uint8_t)(1u << c);
    else
      s->mask0 &= (uint8_t)~(1u << c);
    break;
  case 0x0B: /* mode */
    s->ch[value & 3u].mode = value;
    break;
  case 0x0C: /* clear flip-flop */
    s->flipflop0 = 0;
    break;
  case 0x0D: /* master clear */
    isa8888_vdma_reset(s);
    return ISA8888_VDMA_RESET;
  case 0x0E: /* clear all masks */
    for (i = 0; i < 4; ++i)
      s->ch[i].masked = 0;
    s->mask0 = 0;
    break;
  case 0x0F: /* write all masks */
    for (i = 0; i < 4; ++i)
      s->ch[i].masked = (uint8_t)((value >> i) & 1u);
    s->mask0 = value & 0x0Fu;
    break;
  default: /* 08h command, 09h request: not modelled */
    break;
  }
  return ISA8888_VDMA_OK;
}

static int out_16bit(isa8888_vdma *s, uint16_t port, uint8_t value)
{
  unsigned i, c;
  if (port <= 0xCF) {
    /* C0h/C2h ch4, C4h/C6h ch5, C8h/CAh ch6, CCh/CEh ch7; odd ports unused. */
    unsigned rel = (unsigned)(port - 0xC0u);
    c = 4u + rel / 4u;
    if (rel % 4u == 0u)
      write_pair(&s->ch[c].base_addr, &s->ch[c].cur_addr, &s->flipflop1, value);
    else if (rel % 4u == 2u)
      write_pair(&s->ch[c].base_count, &s->ch[c].cur_count, &s->flipflop1, value);
    return ISA8888_VDMA_OK;
  }
  switch (port) {
  case 0xD4: /* single mask */
    c = 4u + (value & 3u);
    s->ch[c].masked = (value & 4u) ? 1u : 0u;
    if (s->ch[c].masked)
      s->mask1 |= (uint8_t)(1u << (c - 4u));
    else
      s->mask1 &= (uint8_t)~(1u << (c - 4u));
    break;
  case 0xD6: /* mode */
    s->ch[4u + (value & 3u)].mode = value;
    break;
  case 0xD8: /* clear flip-flop */
    s->flipflop1 = 0;
    break;
  case 0xDA: /* master clear (resets both controllers, as the drivers did) */
    isa8888_vdma_reset(s);
    return ISA8888_VDMA_RESET;
  case 0xDC: /* clear all masks (the cascade bit stays as it was) */
    for (i = 5; i < 8; ++i)
      s->ch[i].masked = 0;
    s->mask1 &= (uint8_t)~0x0Eu;
    break;
  case 0xDE: /* write all masks */
    for (i = 5; i < 8; ++i)
      s->ch[i].masked = (uint8_t)((value >> (i - 4u)) & 1u);
    s->mask1 = value & 0x0Fu;
    break;
  default: /* D0h command, D2h request, odd ports: not modelled */
    break;
  }
  return ISA8888_VDMA_OK;
}

int isa8888_vdma_out(isa8888_vdma *s, uint16_t port, uint8_t value)
{
  uint8_t *pg = page_reg(s, port);
  if (pg) {
    *pg = value;
    return ISA8888_VDMA_OK;
  }
  if (port <= 0x0F)
    return out_8bit(s, port, value);
  if (port >= 0xC0 && port <= 0xDF)
    return out_16bit(s, port, value);
  return ISA8888_VDMA_BAD_PORT;
}

uint8_t isa8888_vdma_in(isa8888_vdma *s, uint16_t port)
{
  uint8_t v;
  uint8_t *pg = page_reg(s, port);
  if (pg)
    return *pg;
  switch (port) {
  case 0x08: v = s->status0; s->status0 = 0; return v;
  case 0xD0: v = s->status1; s->status1 = 0; return v;
  case 0x0F: return s->mask0;
  case 0xDE: return s->mask1;
  default:   return 0xFF;
  }
}

uint32_t isa8888_vdma_legacy_addr(const isa8888_vdma *s, unsigned ch)
{
  uint32_t a;
  if (ch > 7)
    return 0;
  a = ((uint32_t)s->ch[ch].page << 16) | s->ch[ch].cur_addr;
  if (ch >= 5)
    a <<= 1;
  return a;
}

uint32_t isa8888_vdma_byte_count(const isa8888_vdma *s, unsigned ch)
{
  uint32_t c;
  if (ch > 7)
    return 0;
  c = (uint32_t)s->ch[ch].cur_count + 1u;
  if (ch >= 5)
    c <<= 1;
  return c;
}

uint8_t isa8888_vdma_direction(const isa8888_vdma *s, unsigned ch)
{
  if (ch > 7)
    return ISA8888_DMA_DIR_VERIFY;
  switch (s->ch[ch].mode & ISA8888_DMA_MODE_TRANSFER_MASK) {
  case ISA8888_DMA_TRANSFER_READ:  return ISA8888_DMA_DIR_RAM_TO_ISA;
  case ISA8888_DMA_TRANSFER_WRITE: return ISA8888_DMA_DIR_ISA_TO_RAM;
  default:                         return ISA8888_DMA_DIR_VERIFY;
  }
}

int isa8888_vdma_request_for(const isa8888_vdma *s, unsigned ch, isa8888_vdma_request *req)
{
  if (ch > 7 || ch == 4)
    return -1;
  req->channel = (uint8_t)ch;
  req->mode = s->ch[ch].mode;
  req->direction = isa8888_vdma_direction(s, ch);
  req->masked = s->ch[ch].masked;
  req->is16bit = (uint8_t)(ch >= 5);
  req->legacy_addr = isa8888_vdma_legacy_addr(s, ch);
  req->byte_count = isa8888_vdma_byte_count(s, ch);
  return 0;
}

/* SPDX-License-Identifier: MIT */
/*
 * The card's port block as the commands see it (2026-12-23, several cards).
 *
 * it8888ctl's commands and tests name the card's ports as 8000h-8FFFh, the
 * block of the first card.  A second card has another block (9000h-9FFFh).
 * Every IOCTL of this tool passes through here: a port, a decode window or a
 * DDMA base given as 8xxx is moved into the selected card's block on the way to
 * the driver, and moved back in the answers of the commands that compare
 * values.  So 8xxx always means "this card", never the other one.  A port given
 * in the card's real block goes through as it is.
 *
 * With the block at 8000h nothing is changed at all.
 */
#ifndef IT8888_CARD_PORTS_H
#define IT8888_CARD_PORTS_H

static uint32_t xl_alias = 0x8000u;  /* the selected card's block */
static int xl_raw;                   /* 1 = show the driver's answers as they are */

/* to the driver */
static uint16_t xl_real(uint16_t p) {
  return (p & 0xF000u) == 0x8000u ? (uint16_t)((p & 0x0FFFu) | xl_alias) : p;
}
/* from the driver: the card's block reads 8xxx.  A real 8xxx (a window left in
   the wrong block) trades places, so a check for 8340 does not accept it. */
static uint16_t xl_canon(uint16_t p) {
  if ((p & 0xF000u) == xl_alias) return (uint16_t)((p & 0x0FFFu) | 0x8000u);
  if ((p & 0xF000u) == 0x8000u) return (uint16_t)((p & 0x0FFFu) | xl_alias);
  return p;
}
/* IT8888 config registers that hold ports: DDMA bases 40h-4Fh (two per dword),
   I/O windows 58h-6Fh (bits 15:0) */
static uint32_t xl_cfg(uint16_t off, uint8_t width, uint32_t v, uint16_t (*f)(uint16_t)) {
  uint32_t lo = f((uint16_t)(v & 0xFFFFu)), hi = v & 0xFFFF0000u;
  if (v == 0xFFFFFFFFu || (width == 2 && (v & 0xFFFFu) == 0xFFFFu)) return v;   /* no answer */
  if (width != 4 && width != 2) return v;
  if (off >= 0x40 && off < 0x50) {
    if (off == 0x48) lo = v & 0xFFFFu;    /* 48h: PPD and timing, not a port */
    if (width == 4) hi = (uint32_t)f((uint16_t)(v >> 16)) << 16;
    return hi | lo;
  }
  if (off >= 0x58 && off < 0x70 && !(off & 3)) return hi | lo;
  return v;
}

#define XL_BUF (sizeof(IT8888_PORT_BATCH_HEADER) + IT8888_BATCH_MAX_OPS * sizeof(IT8888_PORT_BATCH_OP))
/* the input as the driver gets it: *in, or a changed copy in buf */
static LPVOID xl_in(DWORD code, LPVOID in, DWORD inb, void *buf) {
  if (xl_alias == 0x8000u || !in || inb > XL_BUF) return in;
  switch (code) {
  case IOCTL_IT8888_PORT_READ: case IOCTL_IT8888_PORT_WRITE:
    if (inb < sizeof(IT8888_PORT_ACCESS)) return in;
    memcpy(buf, in, inb);
    ((PIT8888_PORT_ACCESS)buf)->Port = xl_real(((PIT8888_PORT_ACCESS)buf)->Port);
    return buf;
  case IOCTL_IT8888_PORT_BATCH: {
    PIT8888_PORT_BATCH_OP op = (PIT8888_PORT_BATCH_OP)((BYTE *)buf + sizeof(IT8888_PORT_BATCH_HEADER));
    DWORD at;
    memcpy(buf, in, inb);
    for (at = sizeof(IT8888_PORT_BATCH_HEADER); at + sizeof(*op) <= inb; at += sizeof(*op), ++op) op->Port = xl_real(op->Port);
    return buf;
  }
  case IOCTL_IT8888_CFG_WRITE: {
    PIT8888_CFG_ACCESS a = (PIT8888_CFG_ACCESS)buf;
    if (inb < sizeof(*a)) return in;
    memcpy(buf, in, inb);
    a->Value = xl_cfg(a->Offset, a->Width, a->Value, xl_real);
    return buf;
  }
  case IOCTL_IT8888_BRIDGE_IOWIN: {
    PIT8888_BRIDGE_IOWIN w = (PIT8888_BRIDGE_IOWIN)buf;
    if (inb < sizeof(*w)) return in;
    memcpy(buf, in, inb);
    if (w->Base == 0x8000u && w->Limit == 0x8FFFu) { w->Base = xl_alias; w->Limit = xl_alias + 0xFFFu; }
    return buf;
  }
  default:
    return in;
  }
}
/* the answer, in place; port_in = the port as the caller gave it */
static void xl_out(DWORD code, LPVOID out, DWORD outb, uint16_t port_in) {
  if (xl_alias == 0x8000u || !out) return;
  if (code == IOCTL_IT8888_PORT_READ && outb >= sizeof(IT8888_PORT_ACCESS)) {
    ((PIT8888_PORT_ACCESS)out)->Port = port_in;
    return;
  }
  if (xl_raw) return;
  if (code == IOCTL_IT8888_CFG_READ && outb >= sizeof(IT8888_CFG_ACCESS)) {
    PIT8888_CFG_ACCESS a = (PIT8888_CFG_ACCESS)out;
    a->Value = xl_cfg(a->Offset, a->Width, a->Value, xl_canon);
  } else if (code == IOCTL_IT8888_GET_INFO && outb >= sizeof(IT8888_INFO)) {
    PIT8888_INFO f = (PIT8888_INFO)out;
    int i;
    f->Cfg40 = xl_cfg(0x40, 4, f->Cfg40, xl_canon);
    f->Cfg44 = xl_cfg(0x44, 4, f->Cfg44, xl_canon);
    f->Cfg48 = xl_cfg(0x48, 4, f->Cfg48, xl_canon);
    f->Cfg4C = xl_cfg(0x4C, 4, f->Cfg4C, xl_canon);
    for (i = 0; i < 8; ++i) f->DdmaBase[i] = xl_canon((uint16_t)f->DdmaBase[i]);
  } else if (code == IOCTL_IT8888_DDMA_FINISH && outb >= sizeof(IT8888_DDMA_FINISH_RESULT)) {
    PIT8888_DDMA_FINISH_RESULT r = (PIT8888_DDMA_FINISH_RESULT)out;
    r->Base = xl_canon(r->Base);
  } else if ((code == IOCTL_IT8888_DDMA_ARM || code == IOCTL_IT8888_DDMA_START || code == IOCTL_IT8888_DDMA_POLL ||
              code == IOCTL_IT8888_DDMA_STATUS) && outb >= sizeof(IT8888_DDMA_STATUS)) {
    PIT8888_DDMA_STATUS s = (PIT8888_DDMA_STATUS)out;
    s->Base = xl_canon(s->Base);
  }
}
#endif

/* SPDX-License-Identifier: MIT */
/* An NE2000 as a network card: see isa8888_nic.h. */
#include "isa8888_nic.h"
#include <string.h>

/* registers: page 0, * = page 1 */
#define N_CR     0x00u
#define N_PSTART 0x01u                /* PAR0-5* */
#define N_PSTOP  0x02u
#define N_BNRY   0x03u
#define N_TSR    0x04u                /* read; write: TPSR */
#define N_TBCR0  0x05u
#define N_TBCR1  0x06u
#define N_ISR    0x07u                /* CURR* */
#define N_RSAR0  0x08u                /* MAR0-7* */
#define N_RSAR1  0x09u
#define N_RBCR0  0x0Au
#define N_RBCR1  0x0Bu
#define N_RCR    0x0Cu
#define N_TCR    0x0Du
#define N_DCR    0x0Eu
#define N_IMR    0x0Fu
#define N_DATA   0x10u

#define CR_STOP  0x21u
#define CR_ON    0x22u
#define CR_AS_IS 0x20u                /* neither starts nor stops it */
#define CR_SEND  0x26u
#define CR_TXP   0x04u
#define CR_PAGE1 0x40u
#define CR_READ  0x0Au
#define CR_WRITE 0x12u

#define ISR_RX   0x01u
#define ISR_RXE  0x04u
#define ISR_OVW  0x10u
#define ISR_RDC  0x40u

#define RAM_PAGE 0x40u                /* buffer RAM starts at 4000h */
#define TX_PAGES 6u                   /* one full frame */
#define TX_WAIT_US  50000u            /* 16 collisions take less */
#define RDC_WAIT_US 20000u

static int rd(isa8888_nic *n, unsigned reg, uint8_t *v)
{
  if (n->broken || n->be->port_read(n->be->ctx, (uint16_t)(n->base + reg), v) != 0) {
    n->broken = 1;
    return -1;
  }
  n->wrote = 0;
  return 0;
}

static int gap(isa8888_nic *n)
{
  uint8_t v;
  return n->wrote ? rd(n, N_ISR, &v) : 0;
}

static int wr(isa8888_nic *n, unsigned reg, unsigned v)
{
  if (gap(n) != 0)
    return -1;
  if (n->broken || n->be->port_write(n->be->ctx, (uint16_t)(n->base + reg), (uint8_t)v) != 0) {
    n->broken = 1;
    return -1;
  }
  n->wrote = 1;
  return 0;
}

static uint32_t now(isa8888_nic *n) { return (uint32_t)n->be->now_us(n->be->ctx); }

/* The chip's own DMA, between its RAM and the data port. */
static int remote(isa8888_nic *n, unsigned addr, unsigned count, unsigned cmd)
{
  return wr(n, N_CR, CR_ON) || wr(n, N_ISR, ISR_RDC) ||
         wr(n, N_RBCR0, count & 0xFFu) || wr(n, N_RBCR1, count >> 8) ||
         wr(n, N_RSAR0, addr & 0xFFu) || wr(n, N_RSAR1, addr >> 8) || wr(n, N_CR, cmd) ? -1 : 0;
}

static int remote_end(isa8888_nic *n)
{
  uint32_t t = now(n);
  uint8_t v;
  do {
    if (rd(n, N_ISR, &v))
      return -1;
    if (v & ISR_RDC)
      break;
  } while (now(n) - t < RDC_WAIT_US);
  return wr(n, N_CR, CR_ON);          /* ends one that hangs, too */
}

static int data_in(isa8888_nic *n, uint8_t *to, unsigned count)
{
  const isa8888_backend *be = n->be;
  uint16_t w;
  uint8_t odd;
  if (n->slot8 || !be->port_read16) {
    while (count--)
      if (rd(n, N_DATA, to++))
        return -1;
    return 0;
  }
  if (gap(n))
    return -1;
  for (; count > 1u; count -= 2u) {
    if (be->port_read16(be->ctx, (uint16_t)(n->base + N_DATA), &w) != 0) {
      n->broken = 1;
      return -1;
    }
    *to++ = (uint8_t)w;
    *to++ = (uint8_t)(w >> 8);
  }
  if (count) {
    if (be->port_read16(be->ctx, (uint16_t)(n->base + N_DATA), &w) != 0) {
      n->broken = 1;
      return -1;
    }
    odd = (uint8_t)w;
    *to = odd;
  }
  return 0;
}

static int data_out(isa8888_nic *n, const uint8_t *from, unsigned count, unsigned zeros)
{
  const isa8888_backend *be = n->be;
  unsigned i, total = count + zeros;
  if (n->slot8 || !be->port_write16) {
    for (i = 0; i < total; ++i)
      if (wr(n, N_DATA, i < count ? *from++ : 0u))
        return -1;
    return 0;
  }
  for (i = 0; i < total; i += 2u) {
    unsigned v = i < count ? *from++ : 0u;
    if (i + 1u < count)
      v |= (unsigned)*from++ << 8;
    if (gap(n))
      return -1;
    if (be->port_write16(be->ctx, (uint16_t)(n->base + N_DATA), (uint16_t)v) != 0) {
      n->broken = 1;
      return -1;
    }
    n->wrote = 1;
  }
  return 0;
}

static unsigned round_up(const isa8888_nic *n, unsigned count) { return n->slot8 ? count : (count + 1u) & ~1u; }

static unsigned rcr_of(const isa8888_nic *n)
{
  switch (n->mode) {
  case ISA8888_NIC_OFF:   return 0x20u;
  case ISA8888_NIC_OWN:   return 0x00u;
  case ISA8888_NIC_BCAST: return 0x04u;
  case ISA8888_NIC_ALL:   return 0x1Cu;
  }
  return 0x0Cu;
}

/* page 1: the address, the ring's write pointer, the multicast filter */
static int page1(isa8888_nic *n, int curr)
{
  int rc = 0;
  unsigned i;
  uint8_t all = (uint8_t)(n->mode >= ISA8888_NIC_ALLMC ? 0xFFu : 0u), v;
  if (n->lock)
    n->lock(n->lock_ctx);
  /* the reads between the writes read CURR here, which harms nothing */
  rc = wr(n, N_CR, CR_PAGE1 | CR_AS_IS);
  for (i = 0; i < 6u && !rc; ++i)
    rc = wr(n, 1u + i, n->mac[i]);
  if (!rc && curr)
    rc = wr(n, N_ISR, n->rx_at);
  for (i = 0; i < 8u && !rc; ++i)
    rc = wr(n, 8u + i, n->mar[i] | all);
  if (!rc)
    rc = wr(n, N_CR, CR_AS_IS);
  if (!rc)
    rc = rd(n, N_ISR, &v);
  if (n->unlock)
    n->unlock(n->lock_ctx);
  return rc ? -1 : 0;
}

static int start(isa8888_nic *n)
{
  uint8_t v;
  uint32_t t;
  if (wr(n, N_CR, CR_STOP))
    return -1;
  t = now(n);                         /* a frame on its way in or out ends first */
  do {
    if (rd(n, N_ISR, &v))
      return -1;
  } while (now(n) - t < 1600u);
  n->rx_at = (uint8_t)(n->rx_first + 1u);
  n->rx_len = 0;
  n->tx_busy = 0;
  n->full = 0;
  if (wr(n, N_DCR, n->slot8 ? 0x48u : 0x49u) || wr(n, N_RBCR0, 0) || wr(n, N_RBCR1, 0) ||
      wr(n, N_RCR, 0x20u) || wr(n, N_TCR, 0x02u) ||
      wr(n, N_PSTART, n->rx_first) || wr(n, N_BNRY, n->rx_first) || wr(n, N_PSTOP, n->rx_stop) ||
      wr(n, N_ISR, 0xFFu) || page1(n, 1) ||
      wr(n, N_CR, CR_ON) || wr(n, N_TCR, 0) || wr(n, N_RCR, rcr_of(n)))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_open(isa8888_nic *n, const isa8888_backend *be, uint16_t base, const isa8888_ne2k *found, unsigned mode)
{
  void (*lk)(void *) = n->lock, (*ul)(void *) = n->unlock;
  void *lc = n->lock_ctx;
  memset(n, 0, sizeof(*n));
  n->lock = lk;
  n->unlock = ul;
  n->lock_ctx = lc;
  n->be = be;
  n->base = base;
  n->wrote = 1;
  n->slot8 = found->slot8 != 0;
  memcpy(n->mac, found->mac, 6);
  n->mode = (uint8_t)mode;
  n->tx_slots = n->slot8 ? 1u : 2u;
  n->rx_first = (uint8_t)(RAM_PAGE + n->tx_slots * TX_PAGES);
  n->rx_stop = n->slot8 ? 0x60u : 0x80u;
  if (wr(n, N_CR, CR_STOP) || wr(n, N_IMR, 0))
    return -1;
  return start(n);
}

int isa8888_nic_close(isa8888_nic *n)
{
  uint8_t v;
  if (wr(n, N_CR, CR_ON) || wr(n, N_IMR, 0) || wr(n, N_RCR, 0x20u) || wr(n, N_CR, CR_STOP) || wr(n, N_ISR, 0xFFu))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_irq(isa8888_nic *n, int on)
{
  uint8_t v;
  if (wr(n, N_IMR, on ? ISA8888_NIC_WANTS : 0u))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_raise(isa8888_nic *n)
{
  uint8_t b[2], v;
  if (remote(n, RAM_PAGE << 8, 2, CR_READ) || data_in(n, b, 2) || remote_end(n) || wr(n, N_IMR, ISR_RDC))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_mode(isa8888_nic *n, unsigned mode)
{
  uint8_t v;
  n->mode = (uint8_t)mode;
  if (page1(n, 0) || wr(n, N_RCR, rcr_of(n)))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_address(isa8888_nic *n, const uint8_t mac[6])
{
  memcpy(n->mac, mac, 6);
  return isa8888_nic_mode(n, n->mode);
}

int isa8888_nic_multicast(isa8888_nic *n, const uint8_t *list, unsigned count)
{
  unsigned i, k, b;
  memset(n->mar, 0, sizeof n->mar);
  for (i = 0; i < count; ++i, list += 6) {
    uint32_t crc = 0xFFFFFFFFul;      /* the top 6 bits of the address's checksum */
    for (k = 0; k < 6u; ++k)
      for (b = 0; b < 8u; ++b) {
        unsigned x = ((unsigned)(crc >> 31) ^ (list[k] >> b)) & 1u;
        crc <<= 1;
        if (x)
          crc ^= 0x04C11DB7ul;
      }
    k = (unsigned)(crc >> 26);
    n->mar[k >> 3] |= (uint8_t)(1u << (k & 7u));
  }
  return isa8888_nic_mode(n, n->mode);
}

/* The ring was full (DP8390 datasheet, "overflow of the receive buffer ring"):
   the chip is stopped, the ring is emptied in the usual way, and it goes on.
   What it was sending may be lost, like any frame on a network. */
static int overrun(isa8888_nic *n)
{
  uint32_t t = now(n);
  uint8_t v;
  n->overruns++;
  if (wr(n, N_CR, CR_STOP))
    return -1;
  do {
    if (rd(n, N_ISR, &v))
      return -1;
  } while (now(n) - t < 1600u);
  if (wr(n, N_RBCR0, 0) || wr(n, N_RBCR1, 0) || wr(n, N_TCR, 0x02u) || wr(n, N_CR, CR_ON))
    return -1;
  n->tx_busy = 0;
  return 0;
}

static int go_on(isa8888_nic *n)
{
  uint8_t v;
  n->full = 0;
  if (wr(n, N_ISR, ISR_OVW) || wr(n, N_TCR, 0))
    return -1;
  return rd(n, N_ISR, &v);
}

int isa8888_nic_rx(isa8888_nic *n, unsigned *len)
{
  uint8_t isr, curr, h[4];
  unsigned pages, after;
  if (n->rx_len) {
    *len = n->rx_len;
    return 1;
  }
  for (;;) {
    if (rd(n, N_ISR, &isr))
      return -1;
    if (isr & ISR_OVW) {
      if (overrun(n))
        return -1;
      n->full = 1;                    /* loopback until the ring has room */
    }
    if ((isr & (ISR_RX | ISR_RXE)) && wr(n, N_ISR, ISR_RX | ISR_RXE))
      return -1;
    if (gap(n))
      return -1;
    if (n->lock)
      n->lock(n->lock_ctx);
    if (wr(n, N_CR, CR_PAGE1 | CR_ON) || rd(n, N_ISR, &curr) || wr(n, N_CR, CR_ON) || rd(n, N_ISR, &isr)) {
      if (n->unlock)
        n->unlock(n->lock_ctx);
      return -1;
    }
    if (n->unlock)
      n->unlock(n->lock_ctx);
    if (curr == n->rx_at)
      return n->full && go_on(n) ? -1 : 0;
    if (remote(n, (unsigned)n->rx_at << 8, 4, CR_READ) || data_in(n, h, 4) || remote_end(n))
      return -1;
    *len = (h[2] | ((unsigned)h[3] << 8)) - 4u;    /* the card counts the checksum */
    pages = (*len + 4u + 4u + 255u) >> 8;
    after = n->rx_at + pages;
    if (after >= n->rx_stop)
      after -= (unsigned)(n->rx_stop - n->rx_first);
    if (h[1] != after || *len < 14u || *len > ISA8888_NIC_MAX + 4u || curr < n->rx_first || curr >= n->rx_stop) {
      /* not a packet: whatever happened, start with an empty ring */
      n->resyncs++;
      if (start(n))
        return -1;
      return 0;
    }
    n->rx_after = h[1];
    n->rx_len = (uint16_t)*len;
    if (h[0] & 1u) {
      n->rx++;
      return gap(n) ? -1 : 1;
    }
    n->rx_errors++;
    if (isa8888_nic_rx_done(n))
      return -1;
  }
}

int isa8888_nic_rx_read(isa8888_nic *n, unsigned off, uint8_t *to, unsigned count)
{
  unsigned at = ((unsigned)n->rx_at << 8) + 4u + off, stop = (unsigned)n->rx_stop << 8, k;
  if (at >= stop)
    at -= (unsigned)(n->rx_stop - n->rx_first) << 8;
  while (count) {
    k = at + count > stop ? stop - at : count;
    if (remote(n, at, round_up(n, k), CR_READ) || data_in(n, to, k) || remote_end(n))
      return -1;
    to += k;
    count -= k;
    at = (unsigned)n->rx_first << 8;
  }
  return gap(n);
}

int isa8888_nic_rx_done(isa8888_nic *n)
{
  n->rx_len = 0;
  n->rx_at = n->rx_after;
  if (wr(n, N_BNRY, n->rx_at == n->rx_first ? n->rx_stop - 1u : n->rx_at - 1u))
    return -1;
  return n->full ? go_on(n) : gap(n);
}

int isa8888_nic_send(isa8888_nic *n, const uint8_t *data, unsigned len)
{
  unsigned page = RAM_PAGE + n->tx_slot * TX_PAGES, pass, full = len < ISA8888_NIC_MIN ? ISA8888_NIC_MIN : len;
  uint32_t t;
  uint8_t v;
  int rc = 0;
  /* two buffers: the next one goes in while the last is on the wire */
  for (pass = n->tx_slots == 1u ? 0u : 1u; pass < 3u; ++pass) {
    if (pass == 1u) {
      if (remote(n, page << 8, round_up(n, full), CR_WRITE) || data_out(n, data, len, full - len) || remote_end(n))
        return -1;
      if (n->tx_slots == 1u)
        break;
      continue;
    }
    if (!n->tx_busy)
      continue;
    for (t = now(n);;) {
      if (rd(n, N_CR, &v))
        return -1;
      if (!(v & CR_TXP))
        break;
      if (now(n) - t > TX_WAIT_US) {
        rc = 1;                       /* no cable on an old card, or a dead network */
        break;
      }
    }
    if (rd(n, N_TSR, &v))
      return -1;
    n->tx_busy = 0;
    if (rc || (v & 0x38u))            /* given up, no carrier, buffer ran dry */
      n->tx_errors++;
    if (rc)
      return start(n) ? -1 : 1;
  }
  if (wr(n, N_TSR, page) || wr(n, N_TBCR0, full & 0xFFu) || wr(n, N_TBCR1, full >> 8) || wr(n, N_CR, CR_SEND))
    return -1;
  n->tx_busy = 1;
  n->tx++;
  if (++n->tx_slot >= n->tx_slots)
    n->tx_slot = 0;
  return rd(n, N_ISR, &v);
}

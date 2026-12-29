/* SPDX-License-Identifier: MIT */
/*
 * The service contract straight on the hardware: see
 * include/isa8888/service_hw.h.
 *
 * Each function names the Windows code whose bus cycles it repeats:
 * backends/win32/isa8888_backend_win32.c (w_*, dev_ioctl) and
 * it8888vdma/driver (ddma.c, it8888_pci.c, it8888_io.c).  Needs hw/ddma.c
 * and hw/it8888_cfg.c in the same build.
 */
#include "../include/isa8888/service_hw.h"
#include "../include/isa8888/ddma.h"
#include "../include/isa8888/it8888_cfg.h"

#define SVC_SLOW_US_DEFAULT   20000ul
#define SVC_GUARD_GAP_DEFAULT 10000ul
#define SVC_ALLOW_DEFAULT     0x0Au
/* it8888vdma It8888DdmaFinish: up to 20 reads of 04h, 10 ms apart. */
#define SVC_FINISH_TRIES      20u
#define SVC_FINISH_WAIT_MS    10u

static uint32_t opt_slow_us(const isa8888_svc *s)
{
  return s->o.slow_us ? s->o.slow_us : SVC_SLOW_US_DEFAULT;
}

/* ---- time ---- */

static uint32_t ticks(isa8888_svc *s)
{
  uint32_t t = s->p.ticks_us(s->p.ctx);
  if (t < s->t_last) {
    /* A small step back is a clock glitch, not a wrap: hold the last time,
       so no deadline jumps 71 minutes ahead and no access reads as slow. */
    if (s->t_last - t < 0x80000000u)
      return s->t_last;
    s->t_high++;
  }
  s->t_last = t;
  return t;
}

static uint64_t now_us(isa8888_svc *s)
{
  uint32_t t = ticks(s);
  return ((uint64_t)s->t_high << 32) | t;
}

static void spin_us(isa8888_svc *s, uint32_t us)
{
  uint32_t t0;
  if (s->p.delay_us) {
    s->p.delay_us(s->p.ctx, us);
    return;
  }
  t0 = ticks(s);
  while ((uint32_t)(ticks(s) - t0) < us) {
  }
}

static void sleep_ms(isa8888_svc *s, uint32_t ms)
{
  if (s->p.sleep_ms) {
    s->p.sleep_ms(s->p.ctx, ms);
    return;
  }
  while (ms--)
    spin_us(s, 1000u);
}

/* ---- timed bus accesses (it8888vdma It8888AccBegin/End, mode RECORD) ---- */

static void acc_end(isa8888_svc *s, uint32_t t0, uint8_t kind, uint16_t where,
                    uint32_t *us_out)
{
  uint32_t us = (uint32_t)(ticks(s) - t0);
  s->st.accesses++;
  if (us > s->st.max_us) {
    s->st.max_us = us;
    s->st.max_where = where;
    s->st.max_kind = kind;
  }
  if (us >= opt_slow_us(s)) {
    s->st.slow++;
    if (s->o.stop_on_slow && !s->block) {
      s->block = 1;
      s->st.blocks++;
    }
  }
  if (us_out)
    *us_out = us;
}

/* stop_on_slow: 1 = an access was slow, nothing more goes out, not even the
   rest of a call that had begun. */
static int halted(const isa8888_svc *s) { return s->o.stop_on_slow && s->block; }

static int io_r8(isa8888_svc *s, uint16_t port, uint8_t *v, uint32_t *us)
{
  uint32_t t0;
  int rc;
  if (halted(s))
    return -1;
  t0 = ticks(s);
  rc = s->p.io_read8(s->p.ctx, port, v);
  acc_end(s, t0, ISA8888_SVC_ACC_PORT_READ, port, us);
  return rc;
}

static int io_w8(isa8888_svc *s, uint16_t port, uint8_t v)
{
  uint32_t t0;
  int rc;
  if (halted(s))
    return -1;
  t0 = ticks(s);
  rc = s->p.io_write8(s->p.ctx, port, v);
  acc_end(s, t0, ISA8888_SVC_ACC_PORT_WRITE, port, 0);
  return rc;
}

/* It8888PciReadRaw */
static int cfg_rd_raw(isa8888_svc *s, uint8_t off, uint8_t width, uint32_t *v,
                      uint32_t *us)
{
  uint32_t t0;
  int rc;
  if (halted(s))
    return -1;
  t0 = ticks(s);
  rc = s->p.cfg_read(s->p.ctx, off, width, v);
  acc_end(s, t0, ISA8888_SVC_ACC_CFG_READ, off, us);
  return rc;
}

/* It8888CfgSettle + It8888PciReadRaw (It8888PciRead) */
static int cfg_rd(isa8888_svc *s, uint8_t off, uint8_t width, uint32_t *v)
{
  uint32_t dummy = 0;
  (void)cfg_rd_raw(s, 0x00, 4, &dummy, 0);
  return cfg_rd_raw(s, off, width, v, 0);
}

static void refresh_bases(isa8888_svc *s);

/* It8888PciWrite: settle, write, and a new window base read after a write
   to 40h-4Ch, as the driver does. */
static int cfg_wr(isa8888_svc *s, uint8_t off, uint8_t width, uint32_t v)
{
  uint32_t dummy = 0, t0;
  int rc;
  (void)cfg_rd_raw(s, 0x00, 4, &dummy, 0);
  if (halted(s))
    return -1;
  t0 = ticks(s);
  rc = s->p.cfg_write(s->p.ctx, off, width, v);
  acc_end(s, t0, ISA8888_SVC_ACC_CFG_WRITE, off, 0);
  if (rc)
    return rc;
  if (off >= ISA8888_CFG_DDMA_CH01 && off <= ISA8888_CFG_DDMA_CH67)
    refresh_bases(s);
  return 0;
}

/* It8888RefreshDdmaBases */
static void refresh_bases(isa8888_svc *s)
{
  uint8_t ch;
  for (ch = 0; ch < 8; ch = (uint8_t)(ch + 2)) {
    uint32_t v = 0;
    if (cfg_rd(s, isa8888_cfg_ddma_reg(ch), 4, &v) == 0) {
      s->ddma_base[ch] = isa8888_cfg_ddma_base(v, ch);
      s->ddma_base[ch + 1] = isa8888_cfg_ddma_base(v, (uint8_t)(ch + 1));
    }
  }
}

/* ---- the rule 6 guard and the arm/finish gate (backends/win32 dev_ioctl) ---- */

/* it8888vdma It8888PortAllowed: the ports the driver lets a program touch
   (the high alias window, which holds the IT8888's DDMA windows, and the
   usual low card ranges).  Width 1, 2 or 4; the first port only. */
static int port_allowed(uint16_t port, uint8_t width)
{
  if (!(width == 1 || width == 2 || width == 4))
    return 0;
  return (port >= 0x1000u) ||   /* the high alias window, wherever it is (8000h by default) */
         (port >= 0x220u && port <= 0x22Fu) || (port >= 0x240u && port <= 0x24Fu) ||
         (port >= 0x260u && port <= 0x26Fu) || (port >= 0x280u && port <= 0x28Fu) ||
         (port >= 0x300u && port <= 0x31Fu) || (port >= 0x330u && port <= 0x337u) ||
         (port >= 0x388u && port <= 0x38Bu);
}

/* A write to the IT8888's own DDMA registers is not a card write. */
static int is_ddma_reg(uint16_t port)
{
  return ISA8888_IS_DDMA_REG(port);
}

/* Before a call that makes a config cycle or a DDMA-window access.
   gate: also the timed config read (arm and finish).  guard: the guard read
   may run (not before a finish).  0 = go on. */
static int guard_before(isa8888_svc *s, int guard, int gate)
{
  if (s->block)
    return -1;
  if (!s->o.guard_port)
    return 0;
  if (guard && s->wpend) {
    uint8_t v;
    uint32_t us = 0, t1;
    int rc = io_r8(s, s->o.guard_port, &v, &us);
    s->st.guard_reads++;
    if (rc || us >= opt_slow_us(s)) {
      s->block = 1;
      s->st.blocks++;
      return -1;
    }
    s->wpend = 0;
    t1 = ticks(s);
    {
      uint32_t gap = s->o.guard_gap_us ? s->o.guard_gap_us : SVC_GUARD_GAP_DEFAULT;
      while ((uint32_t)(ticks(s) - t1) < gap) {
      }
    }
  }
  if (gate) {
    uint32_t v = 0, us = 0;
    int rc = cfg_rd_raw(s, 0x00, 4, &v, &us);
    s->st.gates++;
    if (rc || us >= opt_slow_us(s)) {
      s->block = 1;
      s->st.blocks++;
      return -1;
    }
    s->wpend = 0;
  }
  return 0;
}

/* ---- DDMA (it8888vdma driver/ddma.c with its default switches) ---- */

/* DdmaSettle: the config read before a window burst. */
static void ddma_settle(isa8888_svc *s)
{
  uint32_t v = 0;
  (void)cfg_rd_raw(s, 0x00, 4, &v, 0);
}

static int unmask_allowed(const isa8888_svc *s, uint8_t ch)
{
  uint8_t mask = s->o.channel_allow ? s->o.channel_allow : SVC_ALLOW_DEFAULT;
  return isa8888_ddma_unmask_allowed(mask, ch);
}

/* It8888DdmaArm: NO_CFG_INIT and MASTER_CLEAR always, UNMASK as asked,
   auto-init as asked. */
static int drv_arm_dir(isa8888_svc *s, uint8_t ch, uint8_t dir, uint32_t off,
                       uint32_t count, int unmask, int auto_init)
{
  isa8888_ddma_arm arm;
  isa8888_ddma_plan plan;
  uint8_t i;
  uint16_t base;

  if (s->p.dma_size == 0)
    return -1;
  if (isa8888_ddma_check_request(ch, dir, count, off,
                                 s->p.dma_size) != ISA8888_DDMA_OK)
    return -1;
  if (unmask && !unmask_allowed(s, ch))
    return -1;
  if (isa8888_ddma_check_address(s->p.dma_phys + off, 0) != ISA8888_DDMA_OK)
    return -1;
  base = s->ddma_base[ch];
  if (base == 0)
    return -1;

  ddma_settle(s);
  arm.address = s->p.dma_phys + off;
  arm.count = count;
  arm.command = ISA8888_DDMA_COMMAND_NORMAL;
  arm.mode = isa8888_ddma_mode(ch, dir, auto_init);
  arm.flags = (uint8_t)(ISA8888_DDMA_ARM_MASTER_CLEAR |
                        (unmask ? ISA8888_DDMA_ARM_UNMASK : 0u));
  arm.mask_value = 0;
  isa8888_ddma_plan_arm(&plan, &arm);
  for (i = 0; i < plan.count; ++i)
    if (io_w8(s, (uint16_t)(base + plan.w[i].offset), plan.w[i].value))
      return -1;
  s->ch = ch;
  s->base = base;
  s->st.arms++;
  return 0;
}

/* RAM->ISA from buffer offset 0 (sound cards) */
static int drv_arm(isa8888_svc *s, uint8_t ch, uint32_t count, int unmask,
                   int auto_init)
{
  return drv_arm_dir(s, ch, ISA8888_DDMA_DIR_RAM_TO_ISA, 0, count, unmask, auto_init);
}

/* It8888DdmaStart */
static int drv_start(isa8888_svc *s)
{
  if (s->base == 0)
    return -1;
  if (!unmask_allowed(s, s->ch))
    return -1;
  ddma_settle(s);
  if (io_w8(s, (uint16_t)(s->base + ISA8888_DDMA_REG_MASK), ISA8888_DDMA_MASK_CLEAR))
    return -1;
  s->st.starts++;
  return 0;
}

/* It8888DdmaFinish (FinishRaw, then the 04h retries and the 54h clear). */
static void drv_finish(isa8888_svc *s)
{
  uint32_t cs = ISA8888_CFG_NO_ANSWER;
  uint32_t tries;

  s->fin_retries = 0;
  s->fin_cfg54 = 0;
  if (s->base != 0) {
    isa8888_ddma_plan plan;
    uint8_t i;
    ddma_settle(s);
    isa8888_ddma_plan_finish(&plan, ISA8888_DDMA_MASK_SET_LEGACY);
    for (i = 0; i < plan.count; ++i)
      (void)io_w8(s, (uint16_t)(s->base + plan.w[i].offset), plan.w[i].value);
  }
  s->st.finishes++;
  for (tries = 0; tries < SVC_FINISH_TRIES; tries++) {
    cs = ISA8888_CFG_NO_ANSWER;
    (void)cfg_rd(s, ISA8888_PCI_CFG_COMMAND, 4, &cs);
    if (cs != ISA8888_CFG_NO_ANSWER)
      break;
    sleep_ms(s, SVC_FINISH_WAIT_MS);
  }
  s->fin_retries = tries;
  s->fin_cmdstat = cs;
  if (cs != ISA8888_CFG_NO_ANSWER) {
    uint32_t v54 = 0;
    if (cfg_rd(s, ISA8888_CFG_54, 4, &v54) == 0) {
      s->fin_cfg54 = v54;
      if (v54 & ISA8888_CFG54_W1C_OVERFLOW)
        (void)cfg_wr(s, ISA8888_CFG_54, 4, v54 | ISA8888_CFG54_W1C_OVERFLOW);
    }
  }
}

/* backends/win32 finish_locked */
static int cfg_gate(isa8888_svc *s);
static int finish_locked(isa8888_svc *s, int *gone)
{
  int gate = s->read_armed;
  s->armed = 0;
  s->read_armed = 0;
  if (gate && cfg_gate(s)) {   /* no window writes after a slow one */
    if (gone)
      *gone = 1;
    return -1;
  }
  if (guard_before(s, 0, 1)) {
    if (gone)
      *gone = 1;
    return -1;
  }
  drv_finish(s);
  if (gone)
    *gone = (s->fin_cmdstat == ISA8888_CFG_NO_ANSWER);
  return 0;
}

/* w_cfg_gate: a timed raw config read of 00h.  0 = answered in time. */
static int cfg_gate(isa8888_svc *s)
{
  uint32_t v = 0, us = 0;
  s->st.gates++;
  if (cfg_rd_raw(s, 0x00, 4, &v, &us) == 0 && us < opt_slow_us(s))
    return 0;
  if (!s->block)
    s->st.blocks++;
  s->block = 1;
  return -1;
}

static void watchdog(isa8888_svc *s)
{
  if (s->armed && s->deadline_us && now_us(s) > s->deadline_us) {
    (void)finish_locked(s, 0);
    s->st.watchdog++;
  }
}

/* ---- the backend ---- */

static int b_port_read(void *ctx, uint16_t port, uint8_t *val)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t us = 0;
  int rc;
  if (s->block)
    return -1;
  rc = port_allowed(port, 1) ? io_r8(s, port, val, &us) : -1;
  if (s->o.guard_port) {
    if (s->wpend && (rc || us >= opt_slow_us(s))) {
      s->block = 1;
      s->st.blocks++;
    } else if (rc == 0) {
      s->wpend = 0;
    }
  }
  return rc ? -1 : 0;
}

static void note_write(isa8888_svc *s, uint16_t port)
{
  if (s->o.guard_port && !is_ddma_reg(port))
    s->wpend = 1;
}

static int b_port_write(void *ctx, uint16_t port, uint8_t val)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  int rc;
  if (s->block)
    return -1;
  rc = port_allowed(port, 1) ? io_w8(s, port, val) : -1;
  note_write(s, port);
  return rc ? -1 : 0;
}

static int b_port_read16(void *ctx, uint16_t port, uint16_t *val)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t t0, us = 0;
  int rc;
  if (s->block)
    return -1;
  rc = -1;
  if (port_allowed(port, 2)) {
    t0 = ticks(s);
    rc = s->p.io_read16(s->p.ctx, port, val);
    acc_end(s, t0, ISA8888_SVC_ACC_PORT_READ, port, &us);
  }
  if (s->o.guard_port) {
    if (s->wpend && (rc || us >= opt_slow_us(s))) {
      s->block = 1;
      s->st.blocks++;
    } else if (rc == 0) {
      s->wpend = 0;
    }
  }
  return rc ? -1 : 0;
}

static int b_port_write16(void *ctx, uint16_t port, uint16_t val)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t t0;
  int rc;
  if (s->block)
    return -1;
  rc = -1;
  if (port_allowed(port, 2)) {
    t0 = ticks(s);
    rc = s->p.io_write16(s->p.ctx, port, val);
    acc_end(s, t0, ISA8888_SVC_ACC_PORT_WRITE, port, 0);
  }
  note_write(s, port);
  return rc ? -1 : 0;
}

static int b_port_write32(void *ctx, uint16_t port, uint32_t val)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t t0;
  int rc;
  if (s->block)
    return -1;
  rc = -1;
  if (port_allowed(port, 4)) {
    t0 = ticks(s);
    rc = s->p.io_write32(s->p.ctx, port, val);
    acc_end(s, t0, ISA8888_SVC_ACC_PORT_WRITE, port, 0);
  }
  note_write(s, port);
  return rc ? -1 : 0;
}

/* It8888PortBatch, writes only: every op checked first, then in order. */
static int batch_run(isa8888_svc *s, const isa8888_port_op *ops, unsigned n)
{
  unsigned i;
  if (n > ISA8888_BATCH_MAX)
    return -1;
  for (i = 0; i < n; ++i) {
    uint8_t w = ops[i].width;
    if (!port_allowed(ops[i].port, w) || (w == 2 && !s->p.io_write16) ||
        (w == 4 && !s->p.io_write32))
      return -1;
  }
  for (i = 0; i < n; ++i) {
    uint32_t t0 = ticks(s);
    int rc;
    if (halted(s))
      return -1;
    if (ops[i].width == 1)
      rc = s->p.io_write8(s->p.ctx, ops[i].port, (uint8_t)ops[i].value);
    else if (ops[i].width == 2)
      rc = s->p.io_write16(s->p.ctx, ops[i].port, (uint16_t)ops[i].value);
    else
      rc = s->p.io_write32(s->p.ctx, ops[i].port, ops[i].value);
    acc_end(s, t0, ISA8888_SVC_ACC_PORT_WRITE, ops[i].port, 0);
    if (rc)
      return -1;
  }
  return 0;
}

static int b_port_batch(void *ctx, const isa8888_port_op *ops, unsigned n)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  int rc;
  if (s->block)
    return -1;
  rc = batch_run(s, ops, n);
  /* backends/win32 marks any batch, sent or refused, as a card write */
  if (s->o.guard_port)
    s->wpend = 1;
  return rc;
}

/* As backends/win32: once blocked with a guard port set, even the host
   memory calls are refused, except a buffer size already known. */
static uint32_t b_dma_buf_size(void *ctx)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  if (s->buf_known)
    return s->p.dma_size;
  if (s->block && s->o.guard_port)
    return 0;
  s->buf_known = s->p.dma_size != 0;
  return s->p.dma_size;
}

static int b_dma_write(void *ctx, uint32_t off, const uint8_t *data, uint32_t n)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  if (s->block && s->o.guard_port)
    return -1;
  if (n == 0 || off > s->p.dma_size || n > s->p.dma_size - off)
    return -1;
  return s->p.dma_write(s->p.ctx, off, data, n) ? -1 : 0;
}

/* w_ddma_arm_start */
static int b_ddma_arm_start(void *ctx, unsigned ch, uint32_t count,
                            uint64_t deadline_us)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  if (ch != 1 && ch != 3)
    return -1;
  if (guard_before(s, 1, 1))
    return -1;
  if (drv_arm(s, (uint8_t)ch, count, 1, 0))
    return -1;
  s->armed = 1;
  s->deadline_us = deadline_us;
  if (guard_before(s, 1, 0) == 0 && drv_start(s) == 0)
    return 0;
  (void)finish_locked(s, 0);
  return -1;
}

/* w_ddma_arm_ring, the proven port path: armed masked, one timed raw config
   read, mode with auto-init at base+0Bh, then start. */
static int b_ddma_arm_ring(void *ctx, unsigned ch, uint32_t count)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  int ok, w16 = s->ch16 && ch == s->ch16;
  if (ch != 1 && ch != 3 && !(w16 && count <= s->ch16_len))
    return -1;
  if (!ISA8888_IS_DDMA_BASE(s->ddma_base[ch]))
    return -1;
  if (guard_before(s, 1, 1))
    return -1;
  if (drv_arm_dir(s, (uint8_t)ch, ISA8888_DDMA_DIR_RAM_TO_ISA, w16 ? s->ch16_off : 0,
                  w16 ? count >> 1 : count, 0, 0))
    return -1;
  s->armed = 1;
  s->deadline_us = 0;
  {
    uint32_t v = 0, us = 0;
    ok = guard_before(s, 1, 0) == 0 && cfg_rd_raw(s, 0x00, 4, &v, &us) == 0 &&
         us < 20000u;
  }
  if (ok) {
    uint16_t port = (uint16_t)(s->ddma_base[ch] + ISA8888_DDMA_REG_MODE);
    ok = !s->block &&
         io_w8(s, port, (uint8_t)(ISA8888_DDMA_MODE_SINGLE | ISA8888_DDMA_MODE_AUTO_INIT |
                                  ISA8888_DDMA_MODE_READ | (ch & 3u))) == 0;
  }
  if (ok && guard_before(s, 1, 0) == 0 && drv_start(s) == 0)
    return 0;
  (void)finish_locked(s, 0);
  return -1;
}

/* w_dma16_open: the IT8888's channel 5 counts words and takes address bits
   A16-A1, with page bit 0 unused (measured, `it8888ctl dma16-test`), so it gets
   the buffer offset whose byte address reads as the ring's word address.  The
   channel is allowed for as long as it is open.  No bus cycle. */
static int b_dma16_open(void *ctx, unsigned ch, uint32_t len, char *err, size_t errlen)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t p = s->p.dma_phys, a;
  const char *why = 0;
  size_t i;
  if (s->ch16)
    s->o.channel_allow = s->ch16_allow;
  s->ch16 = 0;
  if (!ch)
    return 0;
  a = (p & 0xFFFE0000ul) | ((p >> 1) & 0xFFFFul);
  if (a < p)
    a += 0x10000ul;
  if (ch != 5 || !ISA8888_IS_DDMA_BASE(s->ddma_base[5]))
    why = "the IT8888 has no registers for it";
  else if ((p & 1u) || (len & 1u) || !len || (p & 0x1FFFFul) + len > 0x20000ul || a < p ||
           a - p + (len >> 1) > s->p.dma_size || (a & 0xFFFFul) + (len >> 1) > 0x10000ul)
    why = "the memory for the card's DMA has no place for it";
  if (why) {
    for (i = 0; err && i + 1u < errlen && why[i]; ++i)
      err[i] = why[i];
    if (err && errlen)
      err[i] = 0;
    return -1;
  }
  s->ch16 = (uint8_t)ch;
  s->ch16_off = a - p;
  s->ch16_len = len;
  s->ch16_allow = s->o.channel_allow;
  s->o.channel_allow = (uint8_t)((s->o.channel_allow ? s->o.channel_allow : SVC_ALLOW_DEFAULT) | (1u << ch));
  return 0;
}

/* backends/win32 w_dma_read, w_dma_isa_offset, arm_fdc: the floppy, channel 2 */
static int b_dma_read(void *ctx, uint32_t off, uint8_t *data, uint32_t n)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  if (n == 0 || off > s->p.dma_size || n > s->p.dma_size - off)
    return -1;
  return s->p.dma_read(s->p.ctx, off, data, n) ? -1 : 0;
}

static uint32_t b_dma_isa_offset(void *ctx, uint32_t count)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  uint32_t lo = s->p.dma_phys & 0xFFFFul, off = 0;
  if (count == 0 || count > 0x10000ul)
    return 0xFFFFFFFFul;
  if (lo + count > 0x10000ul)
    off = 0x10000ul - lo;
  return off + count <= s->p.dma_size ? off : 0xFFFFFFFFul;
}

/* gate read, arm masked, gate read, command register 00h, start */
static int arm_fdc(isa8888_svc *s, unsigned ch, uint8_t dir, uint32_t off, uint32_t count,
                   uint64_t deadline_us)
{
  if (ch != 2 || !ISA8888_IS_DDMA_BASE(s->ddma_base[2]) || count == 0 || count > 0x10000ul ||
      ((s->p.dma_phys + off) & 0xFFFFul) + count > 0x10000ul || s->block)
    return -1;
  if (cfg_gate(s))
    return -1;
  if (drv_arm_dir(s, 2, dir, off, count, 0, 0))
    return -1;
  s->armed = 1;
  s->read_armed = 1;
  s->deadline_us = deadline_us;
  if (cfg_gate(s)) {
    s->armed = 0;   /* armed but masked: no window write, no finish */
    s->read_armed = 0;
    return -1;
  }
  if (io_w8(s, (uint16_t)(s->base + ISA8888_DDMA_REG_COMMAND), ISA8888_DDMA_COMMAND_NORMAL) == 0 &&
      drv_start(s) == 0)
    return 0;
  (void)finish_locked(s, 0);
  return -1;
}
static int b_ddma_arm_read(void *ctx, unsigned ch, uint32_t off, uint32_t count, uint64_t deadline_us)
{
  return arm_fdc((isa8888_svc *)ctx, ch, ISA8888_DDMA_DIR_ISA_TO_RAM, off, count, deadline_us);
}
static int b_ddma_arm_write(void *ctx, unsigned ch, uint32_t off, uint32_t count, uint64_t deadline_us)
{
  return arm_fdc((isa8888_svc *)ctx, ch, ISA8888_DDMA_DIR_RAM_TO_ISA, off, count, deadline_us);
}

static const char *b_ring_path(void *ctx)
{
  (void)ctx;
  return "arm path: proven (armed masked, config read, mode 59h/5Bh at base+0Bh, start), straight on the hardware";
}

static int b_ddma_finish(void *ctx, int *gone)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  return finish_locked(s, gone);
}

static void b_finish_info(void *ctx, uint32_t *retries, uint32_t *cfg54,
                          uint32_t *cmdstat)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  *retries = s->fin_retries;
  *cfg54 = s->fin_cfg54;
  *cmdstat = s->fin_cmdstat;
}

static uint64_t b_now_us(void *ctx)
{
  return now_us((isa8888_svc *)ctx);
}

static void b_sleep_ms(void *ctx, uint32_t ms)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  sleep_ms(s, ms);
}

static void b_spin_us(void *ctx, uint32_t us)
{
  spin_us((isa8888_svc *)ctx, us);
}

/* w_stop_all */
static void b_stop_all(void *ctx)
{
  isa8888_svc *s = (isa8888_svc *)ctx;
  s->block = 1;
  s->armed = 0;
  s->deadline_us = 0;
}

/* ---- public ---- */

int isa8888_svc_open(isa8888_svc *s, const isa8888_platform *p,
                     const isa8888_svc_opts *o)
{
  unsigned i;
  uint8_t *b = (uint8_t *)s;
  for (i = 0; i < sizeof(*s); ++i)
    b[i] = 0;
  if (!p || !p->io_read8 || !p->io_write8 || !p->cfg_read || !p->cfg_write ||
      !p->ticks_us || (p->dma_size && !p->dma_write))
    return ISA8888_SVC_BAD_ARG;
  /* The IT8888 reaches the first 16 MiB only (backends/win32 w_dma_buf_size) */
  if (p->dma_size && (p->dma_phys >= ISA8888_DDMA_ISA_LIMIT ||
                      p->dma_size > ISA8888_DDMA_ISA_LIMIT - p->dma_phys))
    return ISA8888_SVC_BAD_ARG;
  s->p = *p;
  if (o)
    s->o = *o;
  s->t_last = p->ticks_us(p->ctx);

  if (s->o.default_init) {
    /* It8888ApplyDefaultInit */
    uint32_t cmd = 0;
    uint16_t cmd_new;
    isa8888_cfg_write w[ISA8888_CFG_DEFAULT_COUNT];
    int k, n;
    if (cfg_rd(s, ISA8888_PCI_CFG_COMMAND, 2, &cmd))
      return ISA8888_SVC_CFG_FAIL;
    if (!isa8888_cfg_command_enable((uint16_t)cmd, &cmd_new))
      return ISA8888_SVC_NO_ANSWER;
    if (cfg_wr(s, ISA8888_PCI_CFG_COMMAND, 2, cmd_new))
      return ISA8888_SVC_CFG_FAIL;
    n = isa8888_cfg_default_init(w);
    for (k = 0; k < n; ++k)
      if (cfg_wr(s, w[k].offset, w[k].width, w[k].value))
        return ISA8888_SVC_CFG_FAIL;
  }
  refresh_bases(s);
  return ISA8888_SVC_OK;
}

void isa8888_svc_backend(isa8888_svc *s, isa8888_backend *be)
{
  unsigned i;
  uint8_t *b = (uint8_t *)be;
  for (i = 0; i < sizeof(*be); ++i)
    b[i] = 0;
  be->ctx = s;
  be->port_read = b_port_read;
  be->port_write = b_port_write;
  if (s->p.io_read16)
    be->port_read16 = b_port_read16;
  if (s->p.io_write16)
    be->port_write16 = b_port_write16;
  if (s->p.io_write32)
    be->port_write32 = b_port_write32;
  be->port_batch = b_port_batch;
  be->dma_buf_size = b_dma_buf_size;
  be->dma_write = b_dma_write;
  if (s->p.dma_size) {
    be->ddma_arm_start = b_ddma_arm_start;
    be->ddma_arm_ring = b_ddma_arm_ring;
    be->dma16_open = b_dma16_open;
    if (s->p.dma_read) {
      be->dma_read = b_dma_read;
      be->dma_isa_offset = b_dma_isa_offset;
      be->ddma_arm_read = b_ddma_arm_read;
      be->ddma_arm_write = b_ddma_arm_write;
    }
  }
  be->ddma_finish = b_ddma_finish;
  be->finish_info = b_finish_info;
  be->now_us = b_now_us;
  be->sleep_ms = b_sleep_ms;
  be->spin_us = b_spin_us;
  be->stop_all = b_stop_all;
  be->ddma_ring_path = b_ring_path;
}

void isa8888_svc_poll(isa8888_svc *s)
{
  watchdog(s);
}

void isa8888_svc_close(isa8888_svc *s)
{
  if (s->armed)
    (void)finish_locked(s, 0);
  if (s->o.guard_port && s->wpend && !s->block) {
    uint8_t v;
    if (io_r8(s, s->o.guard_port, &v, 0) == 0)
      s->wpend = 0;
    s->st.guard_reads++;
  }
  s->armed = 0;
}

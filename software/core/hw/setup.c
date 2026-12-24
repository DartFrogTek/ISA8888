/* SPDX-License-Identifier: MIT */
/* One setup per boot: see setup.h. */
#include "../include/isa8888/setup.h"
#include "../include/isa8888/it8888_cfg.h"

static uint16_t su_alias(uint16_t alias) { return alias ? alias : (uint16_t)0x8000u; }

int isa8888_setup_windows(uint16_t alias, int fifth, isa8888_setup_window *out)
{
  static const isa8888_setup_window w[ISA8888_SETUP_WINDOWS + 1] = {
    { ISA8888_CFG_POS_IO1, 7, 0x300 },
    { ISA8888_CFG_POS_IO2, 7, 0x200 },
    { ISA8888_CFG_POS_IO3, 7, 0x780 },
    { ISA8888_CFG_POS_IO4, 7, 0x680 },
    { ISA8888_CFG_POS_IO5, 3, 0x500 },
    { ISA8888_CFG_POS_IO5, 2, 0x5D0 }
  };
  int i;
  for (i = 0; i < ISA8888_SETUP_WINDOWS; ++i) {
    out[i] = w[i == ISA8888_SETUP_WINDOWS - 1 && fifth == ISA8888_SETUP_PGUS ? i + 1 : i];
    out[i].base = (uint16_t)(out[i].base + su_alias(alias));
  }
  return ISA8888_SETUP_WINDOWS;
}

uint16_t isa8888_setup_port(uint16_t alias, uint16_t isa_port)
{
  uint16_t p = (uint16_t)(isa_port & 0x3FFu);
  return (uint16_t)(su_alias(alias) + p + (p < 0x200u || (p >= 0x280u && p < 0x300u) || p >= 0x380u ? 0x400u : 0u));
}

const char *isa8888_setup_step_name(int step)
{
  static const char *const n[ISA8888_STEPS] = {
    "check", "init", "bridges", "memory", "port windows", "link power saving off", "DMA buffer"
  };
  return step >= 0 && step < ISA8888_STEPS ? n[step] : "?";
}

int isa8888_setup_state(const isa8888_setup_ops *ops, uint16_t alias, int *fifth)
{
  isa8888_cfg_write d[ISA8888_CFG_DEFAULT_COUNT];
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint32_t v = 0;
  int i, n, hit = 0, all = 1;

  *fifth = ISA8888_SETUP_VGA;
  if (ops->cfg_read(ops->ctx, 0x00, &v) != 0 || v == 0xFFFFFFFFul)
    return ISA8888_SETUP_SILENT;
  /* DMA windows of channels 0-3: 0 at power-on, only an init sets them */
  n = isa8888_cfg_default_init_at(d, su_alias(alias));
  for (i = 0; i < n; ++i) {
    uint8_t ch;
    if (d[i].offset != ISA8888_CFG_DDMA_CH01 && d[i].offset != ISA8888_CFG_DDMA_CH23)
      continue;
    if (ops->cfg_read(ops->ctx, d[i].offset, &v) != 0 || v == 0xFFFFFFFFul)
      return ISA8888_SETUP_SILENT;
    for (ch = 0; ch < 2; ++ch) {
      uint16_t base = isa8888_cfg_ddma_base(v, ch);
      if (base) hit = 1;
      if (base != isa8888_cfg_ddma_base(d[i].value, ch)) all = 0;
    }
  }
  if (!hit)
    return ISA8888_SETUP_NONE;
  n = isa8888_setup_windows(alias, ISA8888_SETUP_VGA, w);
  for (i = 0; i < n; ++i) {
    if (ops->cfg_read(ops->ctx, w[i].reg, &v) != 0 || v == 0xFFFFFFFFul)
      return ISA8888_SETUP_SILENT;
    if (isa8888_cfg_pos_covers(v, w[i].base, 1ul << w[i].size_log2))
      continue;
    if (i == n - 1) {
      isa8888_setup_windows(alias, ISA8888_SETUP_PGUS, w);
      if (isa8888_cfg_pos_covers(v, w[i].base, 1ul << w[i].size_log2)) {
        *fifth = ISA8888_SETUP_PGUS;
        continue;
      }
    }
    all = 0;
  }
  return all ? ISA8888_SETUP_READY : ISA8888_SETUP_PARTIAL;
}

static int su_windows(const isa8888_setup_ops *ops, uint16_t alias, isa8888_setup_report *r)
{
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint32_t v;
  int i, n = isa8888_setup_windows(alias, ops->fifth, w);
  for (i = 0; i < n; ++i) {
    /* fast, as every window so far: behind an ASM1083 the caller's config
       write makes it slow (isa8888_path_slow_decode) */
    v = isa8888_cfg_pos_decode(w[i].base, w[i].size_log2, ISA8888_POS_IO_SPEED_FAST, 0);
    if (ops->cfg_write(ops->ctx, w[i].reg, v) != 0)
      return 1;
  }
  for (i = 0; i < n; ++i) {
    v = 0;
    if (ops->cfg_read(ops->ctx, w[i].reg, &v) != 0 ||
        !isa8888_cfg_pos_matches(v, w[i].base, w[i].size_log2)) {
      r->bad_reg = w[i].reg;
      r->wrote = isa8888_cfg_pos_decode(w[i].base, w[i].size_log2, ISA8888_POS_IO_SPEED_FAST, 0);
      r->read = v;
      return 1;
    }
  }
  return 0;
}

int isa8888_setup_run(const isa8888_setup_ops *ops, uint16_t alias, isa8888_setup_report *r)
{
  int step, e, may_fail;
  int (*fn)(void *);

  r->state = ISA8888_SETUP_SILENT;
  r->step = ISA8888_STEP_CHECK;
  r->memory = r->aspm = r->dma = 0;
  r->bad_reg = 0;
  r->wrote = r->read = 0;
  if (ops->say) ops->say(ops->ctx, ISA8888_STEP_CHECK, -1);
  r->state = isa8888_setup_state(ops, alias, &r->fifth);
  if (ops->stopped && ops->stopped(ops->ctx))
    r->state = ISA8888_SETUP_SILENT;
  if (ops->say) ops->say(ops->ctx, ISA8888_STEP_CHECK, r->state == ISA8888_SETUP_SILENT);
  if (r->state == ISA8888_SETUP_SILENT || r->state == ISA8888_SETUP_PARTIAL)
    return ISA8888_SETUP_REFUSED;
  if (r->state == ISA8888_SETUP_READY && ops->fifth == ISA8888_SETUP_PGUS && r->fifth != ISA8888_SETUP_PGUS)
    return ISA8888_SETUP_REFUSED;
  if (r->state == ISA8888_SETUP_NONE)
    r->fifth = ops->fifth;

  for (step = r->state == ISA8888_SETUP_READY ? ISA8888_STEP_DMA : ISA8888_STEP_INIT; step < ISA8888_STEPS; ++step) {
    may_fail = step == ISA8888_STEP_MEMORY || step == ISA8888_STEP_ASPM || step == ISA8888_STEP_DMA;
    fn = step == ISA8888_STEP_INIT ? ops->init : step == ISA8888_STEP_BRIDGES ? ops->bridges :
         step == ISA8888_STEP_MEMORY ? ops->memory : step == ISA8888_STEP_ASPM ? ops->aspm :
         step == ISA8888_STEP_DMA ? ops->dma : 0;
    if (!fn && step != ISA8888_STEP_WINDOWS) {
      if (ops->say) ops->say(ops->ctx, step, 2);
      if (may_fail) continue;
      r->step = step;
      return ISA8888_SETUP_FAILED;
    }
    r->step = step;
    if (ops->say) ops->say(ops->ctx, step, -1);
    e = fn ? fn(ops->ctx) : su_windows(ops, alias, r);
    if (ops->say) ops->say(ops->ctx, step, e != 0);
    if ((ops->stopped && ops->stopped(ops->ctx)) || (e != 0 && !may_fail))
      return ISA8888_SETUP_FAILED;
    if (step == ISA8888_STEP_MEMORY) r->memory = e == 0;
    if (step == ISA8888_STEP_ASPM) r->aspm = e == 0;
    if (step == ISA8888_STEP_DMA) r->dma = e == 0;
  }
  return r->state == ISA8888_SETUP_READY ? ISA8888_SETUP_ALREADY : ISA8888_SETUP_OK;
}

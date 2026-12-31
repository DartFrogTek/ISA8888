/* SPDX-License-Identifier: MIT */
/* One setup per boot: see setup.h. */
#include "../include/isa8888/setup.h"
#include "../include/isa8888/it8888_cfg.h"

static uint16_t su_alias(uint16_t alias) { return alias ? alias : (uint16_t)0x8000u; }

int isa8888_setup_windows(uint16_t alias, int alt, isa8888_setup_window *out)
{
  static const isa8888_setup_window w[ISA8888_SETUP_WINDOWS] = {
    { ISA8888_CFG_POS_IO1, 7, 0x300 },
    { ISA8888_CFG_POS_IO2, 7, 0x200 },
    { ISA8888_CFG_POS_IO3, 7, 0x780 },
    { ISA8888_CFG_POS_IO4, 7, 0x680 },
    { ISA8888_CFG_POS_IO5, 3, 0x500 },
    { ISA8888_CFG_POS_IO0, 6, 0x5C0 }
  };
  int i;
  for (i = 0; i < ISA8888_SETUP_WINDOWS; ++i) {
    out[i] = w[i];
    if (!(alt & ISA8888_SETUP_ALT_VGA) && w[i].reg == ISA8888_CFG_POS_IO5) out[i].base = 0xA78;
    if ((alt & ISA8888_SETUP_ALT_SCSI) && w[i].reg == ISA8888_CFG_POS_IO0) { out[i].base = 0x778; out[i].size_log2 = 2; }
    if ((alt & ISA8888_SETUP_ALT_SCSI) && w[i].reg == ISA8888_CFG_POS_IO4) out[i].base = 0x280;
    if ((alt & ISA8888_SETUP_ALT_DISKS) && w[i].reg == ISA8888_CFG_POS_IO4) { out[i].base = 0x778; out[i].size_log2 = 2; }
    out[i].base = (uint16_t)(out[i].base + su_alias(alias));
  }
  return ISA8888_SETUP_WINDOWS;
}

uint16_t isa8888_setup_pnp_port(uint16_t alias) { return (uint16_t)(su_alias(alias) + 0xA79u); }
uint16_t isa8888_setup_scsi_port(uint16_t alias) { return (uint16_t)(su_alias(alias) + 0x779u); }

uint16_t isa8888_setup_scsi_base(uint16_t alias, uint16_t isa_port) { return (uint16_t)(su_alias(alias) + (isa_port & 0x7FFu)); }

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

int isa8888_setup_state(const isa8888_setup_ops *ops, uint16_t alias, int *open)
{
  isa8888_cfg_write d[ISA8888_CFG_DEFAULT_COUNT];
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint32_t v = 0;
  int i, n, hit = 0, all = 1;

  *open = 0;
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
  n = isa8888_setup_windows(alias, 0, w);
  for (i = 0; i < n; ++i) {
    if (ops->cfg_read(ops->ctx, w[i].reg, &v) != 0 || v == 0xFFFFFFFFul)
      return ISA8888_SETUP_SILENT;
    if (isa8888_cfg_pos_covers(v, w[i].base, 1ul << w[i].size_log2)) {
      if (w[i].reg == ISA8888_CFG_POS_IO0) *open |= ISA8888_OPEN_PGUS | ISA8888_OPEN_IDE;
      if (w[i].reg == ISA8888_CFG_POS_IO5) *open |= ISA8888_OPEN_PNP;
    } else if (w[i].reg == ISA8888_CFG_POS_IO0 && isa8888_cfg_pos_covers(v, su_alias(alias) + 0x5D0ul, 4)) {
      *open |= ISA8888_OPEN_PGUS;                   /* the setup until late on 2026-12-26 */
    } else if (w[i].reg == ISA8888_CFG_POS_IO5 && isa8888_cfg_pos_covers(v, su_alias(alias) + 0x500ul, 8)) {
      *open |= ISA8888_OPEN_VGA;
    } else if (w[i].reg == ISA8888_CFG_POS_IO0 && isa8888_cfg_pos_covers(v, su_alias(alias) + 0x778ul, 4)) {
      *open |= ISA8888_OPEN_SCSI;
    } else if (w[i].reg == ISA8888_CFG_POS_IO4 && isa8888_cfg_pos_covers(v, su_alias(alias) + 0x778ul, 4)) {
      *open |= ISA8888_OPEN_SCSI | ISA8888_OPEN_NO_280;
    } else if (w[i].reg == ISA8888_CFG_POS_IO4 && isa8888_cfg_pos_covers(v, su_alias(alias) + 0x280ul, 128)) {
      *open |= ISA8888_OPEN_NO_280 | ISA8888_OPEN_SCSI_280;
    } else if (w[i].reg != ISA8888_CFG_POS_IO0) {   /* the setup before 2026-12-26 left that one alone */
      all = 0;
    }
  }
  return all ? ISA8888_SETUP_READY : ISA8888_SETUP_PARTIAL;
}

static int su_alt(const isa8888_setup_ops *ops)
{
  return (ops->vga ? ISA8888_SETUP_ALT_VGA : 0) | (ops->disks ? ISA8888_SETUP_ALT_DISKS : ops->scsi ? ISA8888_SETUP_ALT_SCSI : 0);
}

static int su_windows(const isa8888_setup_ops *ops, uint16_t alias, isa8888_setup_report *r)
{
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint32_t v;
  int i, n = isa8888_setup_windows(alias, su_alt(ops), w);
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
  r->state = isa8888_setup_state(ops, alias, &r->open);
  if (ops->stopped && ops->stopped(ops->ctx))
    r->state = ISA8888_SETUP_SILENT;
  if (ops->say) ops->say(ops->ctx, ISA8888_STEP_CHECK, r->state == ISA8888_SETUP_SILENT);
  if (r->state == ISA8888_SETUP_SILENT || r->state == ISA8888_SETUP_PARTIAL)
    return ISA8888_SETUP_REFUSED;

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
    if (step == ISA8888_STEP_WINDOWS) r->open = (ops->disks ? ISA8888_OPEN_SCSI | ISA8888_OPEN_NO_280 | ISA8888_OPEN_PGUS | ISA8888_OPEN_IDE :
                                                         ops->scsi ? ISA8888_OPEN_SCSI | ISA8888_OPEN_NO_280 | ISA8888_OPEN_SCSI_280 : ISA8888_OPEN_PGUS | ISA8888_OPEN_IDE) | (ops->vga ? ISA8888_OPEN_VGA : ISA8888_OPEN_PNP);
    if (step == ISA8888_STEP_MEMORY) r->memory = e == 0;
    if (step == ISA8888_STEP_ASPM) r->aspm = e == 0;
    if (step == ISA8888_STEP_DMA) r->dma = e == 0;
  }
  return r->state == ISA8888_SETUP_READY ? ISA8888_SETUP_ALREADY : ISA8888_SETUP_OK;
}

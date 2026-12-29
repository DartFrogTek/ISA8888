/* SPDX-License-Identifier: MIT */
/* A PicoGUS in one of its modes, as its firmware v4.1.1 behaves at the ports (read from its
   source): for test_pgus.c and it8888ctl's fake driver.  10-bit ISA ports. */
#ifndef PGUS_CARD_H
#define PGUS_CARD_H
#include <stdint.h>
#include <string.h>
typedef struct pgus_card {
  unsigned has;                     /* ISA8888_PGUS_* */
  uint16_t mpu, tandy, cms, opl, mouse, cd;   /* port settings, 0 = off */
  uint8_t joy, pad, stick, disc, nousb;       /* joystick on; a gamepad (2: it moves), a mouse, a disc image there */
  /* faults */
  uint8_t mpu_dead, cd_bad, cd_short;
  /* state */
  uint8_t q[16]; int qn, uart; uint64_t mpu_busy;
  uint8_t midi[4096]; int midi_n;
  /* its intelligent mode: one track.  It asks (F0h), gets a time in 5 ms steps and an
     event, plays that when the time has come, and asks again */
  uint8_t mask, want_mask, play, ev[5]; int ev_n; uint64_t ev_t;
  uint8_t psg[256]; int psg_n;
  uint8_t cms_latch, saa_a[2], saa[2][32]; int saa_n;
  uint8_t opl_a, opl_r[256]; uint64_t opl_t; int opl_on;
  /* the disc: 10000 made-up sectors in one track, unless these say otherwise.
     cd_start[n] is where the lead-out starts; cd_audio bit k = track k + 1 is music */
  const uint8_t *cd_iso; uint32_t cd_start[9]; unsigned cd_n, cd_audio; uint8_t cd_err;
  int cd_play; uint32_t cd_at, cd_end; uint64_t cd_when;   /* 1 plays, 2 paused; at cd_at when it was cd_when */
  uint8_t cmd[7], sel, unit, info[32]; int cmd_n, info_n, info_r; uint32_t lba; int left, pos; uint64_t cd_t;
  uint8_t ur[8], rx[64]; int rx_n, rx_r; uint64_t rx_t; int moves;
  uint64_t trig;
} pgus_card;
static void pc_q(pgus_card *c, uint8_t v) { if (c->qn < 16) c->q[c->qn++] = v; }
static uint8_t pc_disc(const pgus_card *c, uint32_t lba, int i)
{
  static const char pvd[] = "\1CD001\1";
#ifdef PC_SECTOR                      /* a disc elsewhere */
  return lba < c->cd_start[1] ? PC_SECTOR(lba, i) : 0xEE;
#endif
  if (c->cd_iso) return lba < c->cd_start[c->cd_n] ? c->cd_iso[lba * 2048u + (unsigned)i] : 0xEE;
  if (c->cd_bad && lba == 20) { static int flip; if (i == 7) return (uint8_t)++flip; }
  if (lba == 16) { if (i < 7) return (uint8_t)pvd[i]; if (i >= 40 && i < 72) return (uint8_t)("TEST DISC                       "[i - 40]); if (i == 80) return 0x10; if (i == 81) return 0x27; return 0; }
  return (uint8_t)(lba * 7u + (unsigned)i * 3u + ((unsigned)i >> 8));
}
static void pc_info(pgus_card *c, const uint8_t *p, int n)
{
  int i;
  for (i = 0; i < n && c->info_n < 31; ++i) c->info[c->info_n++] = p[i];
  if (n >= 0) c->info[c->info_n++] = (uint8_t)(0xA2 | (c->disc ? 0x41 : 0) | (c->cd_play ? 8 : 0) | (c->cd_err ? 0x10 : 0));
}
static void pc_msf(uint8_t *b, uint32_t f) { b[0] = (uint8_t)(f / 4500u); b[1] = (uint8_t)(f / 75u % 60u); b[2] = (uint8_t)(f % 75u); }
static void pc_music(pgus_card *c, uint64_t now)
{
  if (c->cd_play == 1) {
    uint32_t n = (uint32_t)((now - c->cd_when) * 75u / 1000000u);
    if (n) { c->cd_at += n; c->cd_when += (uint64_t)n * 1000000u / 75u; }
    if (c->cd_at >= c->cd_end) { c->cd_at = c->cd_end; c->cd_play = 0; }
  }
}
static void pc_command(pgus_card *c, uint64_t now)
{
  uint8_t b[11];
  uint32_t t;
  unsigned k;
  static const uint8_t ver[12] = { 'C', 'R', '-', '5', '6', '3', '0', '.', '7', '5', 0, 0 };
  if (!c->cd_n) { c->cd_n = 1; c->cd_start[0] = 0; c->cd_start[1] = 10000; }
  pc_music(c, now);
  memset(b, 0, sizeof(b));
  if (c->cmd[0] != 0x8B) c->info_n = c->info_r = 0;
  switch (c->cmd[0]) {
  case 0x83: pc_info(c, ver, 12); break;
  case 0x82: for (k = 0; k < 8; ++k) b[k] = c->cd_err; c->cd_err = 0; pc_info(c, b, 8); break;
  case 0x05: pc_info(c, b, 0); break;
  case 0x8B: b[1] = 1; b[2] = (uint8_t)c->cd_n; pc_msf(b + 3, c->cd_start[c->cd_n] + 150u); pc_info(c, b, 6); break;
  case 0x8C:
    k = c->cmd[2] == 0xAA ? c->cd_n + 1u : c->cmd[2];
    if (k && k <= c->cd_n + 1u) { b[1] = k <= c->cd_n && (c->cd_audio >> (k - 1u) & 1u) ? 0x10 : 0x14; b[2] = (uint8_t)k; pc_msf(b + 4, c->cd_start[k - 1u] + 150u); }
    pc_info(c, b, 8); break;
  case 0x0E:
    t = ((uint32_t)c->cmd[1] * 60u + c->cmd[2]) * 75u + c->cmd[3] - 150u;
    for (k = 0; k + 1u < c->cd_n && t >= c->cd_start[k + 1u]; ++k) { }
    c->cd_play = 0;
    if (c->cd_audio >> k & 1u) { c->cd_play = 1; c->cd_at = t; c->cd_end = ((uint32_t)c->cmd[4] * 60u + c->cmd[5]) * 75u + c->cmd[6] - 150u; c->cd_when = now; }
    else c->cd_err = 0x0E;
    pc_info(c, b, 0); break;
  case 0x0D: if (c->cd_play) { c->cd_play = c->cmd[1] >> 7 ? 1 : 2; c->cd_when = now; } pc_info(c, b, 0); break;
  case 0x01: c->cd_play = 0; pc_info(c, b, 0); break;
  case 0x87:
    for (k = 0; k + 1u < c->cd_n && c->cd_at >= c->cd_start[k + 1u]; ++k) { }
    b[0] = 0x80; b[1] = c->cd_audio >> k & 1u ? 0x10 : 0x14; b[2] = (uint8_t)(k + 1u); b[3] = 1;
    pc_msf(b + 4, c->cd_at + 150u); pc_msf(b + 7, c->cd_at - c->cd_start[k]);
    pc_info(c, b, 11); break;
  case 0x10: c->lba = ((uint32_t)c->cmd[1] * 60u + c->cmd[2]) * 75u + c->cmd[3] - 150u; c->left = c->cmd[6]; c->pos = 0; break;
  default: break;
  }
}
static uint8_t pc_data(pgus_card *c)
{
  uint8_t v;
  if (!c->left) return 0;
  v = pc_disc(c, c->lba, c->pos++);
  if (c->pos == 2048) { c->pos = 0; ++c->lba; if (--c->left == 0) pc_info(c, c->info, 0); if (c->cd_short) c->left = 0; }
  return v;
}
static void pc_smart(pgus_card *c, uint64_t now)
{
  int i;
  if (!c->play || c->ev_n < 2 || (c->ev_n < 4 && c->ev[1] != 0xFC && (c->ev[1] & 0xE0u) != 0xC0u)) return;
  if ((c->ev[1] & 0xE0u) == 0xC0u && c->ev_n < 3) return;
  if (now < c->ev_t + c->ev[0] * 5000ul) return;
  c->ev_t += c->ev[0] * 5000ul;
  if (c->ev[1] == 0xFC) c->play = 0;
  else for (i = 1; i < c->ev_n; ++i) if (c->midi_n < 4096) c->midi[c->midi_n++] = c->ev[i];
  c->ev_n = 0;
  pc_q(c, c->play ? 0xF0 : 0xFC);
}
static int pc_rd(pgus_card *c, uint16_t p, uint8_t *v, uint64_t now)
{
  int i;
  if ((c->has & 0x01u) && c->mpu && (p & 0x3FEu) == c->mpu) {
    if (c->mpu_dead) return 0;
    pc_smart(c, now);
    if (p & 1) { *v = (uint8_t)(0x3F | (c->qn ? 0 : 0x80) | (now < c->mpu_busy ? 0x40 : 0)); return 1; }
    *v = 0xFE;
    if (c->qn) { *v = c->q[0]; for (i = 1; i < c->qn; ++i) c->q[i - 1] = c->q[i]; --c->qn; }
    return 1;
  }
  if ((c->has & 0x02u) && c->joy && p == 0x201) {
    *v = 0x0F;                       /* no gamepad has reported yet: as the firmware starts */
    if (c->pad) { *v = c->pad > 1 ? 0 : 0xD0; for (i = 0; i < 4; ++i) if (c->trig && now < c->trig + 24u + (c->pad > 1 ? c->trig / 1000u % 1090u : 540u)) *v |= (uint8_t)(1 << i); }
    return 1;
  }
  if ((c->has & 0x08u) && c->cms && (p & 0x3F0u) == c->cms) { *v = (p & 15) == 4 ? 0x7F : (p & 15) == 10 || (p & 15) == 11 ? c->cms_latch : 0xFF; return 1; }
  if ((c->has & 0x10u) && c->opl && p == c->opl) { *v = (uint8_t)(c->opl_on && now >= c->opl_t + 80 ? 0xC0 : 0); return 1; }
  if ((c->has & 0x40u) && c->cd && (p & 0x3F0u) == c->cd) {
    if (c->unit) { *v = 0; return 1; }
    switch (p & 15) {
    case 0: if (c->sel) *v = pc_data(c); else *v = c->info_r < c->info_n ? c->info[c->info_r++] : 0; return 1;
    case 1: *v = (uint8_t)(0xFF ^ (c->left ? 2 : 0) ^ (c->info_r < c->info_n ? 4 : 0)); return 1;
    case 2: *v = pc_data(c); return 1;
    default: *v = 0xFF; return 1;
    }
  }
  if ((c->has & 0x20u) && c->mouse && (p & 0x3F8u) == c->mouse) {
    if (c->stick && !c->rx_n && (c->ur[4] & 2) && c->moves < 20 && now > c->rx_t + 16000u && c->rx_t) {   /* it moves: 5 right, 3 up */
      c->rx[0] = 0x4C; c->rx[1] = 5; c->rx[2] = 0x3D; c->rx_n = 3; c->rx_r = 0; c->rx_t = now; ++c->moves;
    }
    switch (p & 7) {
    case 0: *v = c->ur[3] & 0x80 ? c->ur[0] : c->rx_r < c->rx_n ? c->rx[c->rx_r++] : 0; if (c->rx_r == c->rx_n) c->rx_r = c->rx_n = 0; return 1;
    case 5: *v = (uint8_t)(0x60 | (c->rx_n ? 1 : 0)); return 1;
    default: *v = c->ur[p & 7]; return 1;
    }
  }
  return 0;
}
static int pc_wr(pgus_card *c, uint16_t p, uint8_t v, uint64_t now)
{
  if ((c->has & 0x01u) && c->mpu && (p & 0x3FEu) == c->mpu) {
    if (c->mpu_dead) return 0;
    if (!(p & 1) && !c->uart) {
      if (c->want_mask) { c->mask = v; c->want_mask = 0; }
      else if (c->play && c->ev_n < 5) c->ev[c->ev_n++] = v;
      return 1;
    }
    if (!(p & 1)) { if (c->uart && c->midi_n < 4096) c->midi[c->midi_n++] = v; if (c->uart) c->mpu_busy = now + 100; return 1; }
    if (c->uart && v != 0xFF) return 1;
    if (v == 0xFF) { c->mpu_busy = now + (c->uart ? 33000 : 14000); c->qn = 0; if (c->uart) { c->uart = 0; return 1; } }
    if (v == 0xFF || v == 0x05) c->play = 0;
    if (v == 0x3F) c->uart = 1;
    if (v == 0xEC) c->want_mask = 1;
    pc_q(c, 0xFE);
    if (v == 0xAC) pc_q(c, 0x15);
    if (v == 0xAD) pc_q(c, 0x01);
    if (v == 0xAF) pc_q(c, 100);
    if (v == 0x0A && (c->mask & 1)) { c->play = 1; c->ev_n = 0; c->ev_t = now; pc_q(c, 0xF0); }
    return 1;
  }
  if ((c->has & 0x02u) && c->joy && p == 0x201) { c->trig = now; return 1; }
  if ((c->has & 0x04u) && c->tandy && p == c->tandy) { c->psg[c->psg_n++ & 255] = v; return 1; }
  if ((c->has & 0x08u) && c->cms && (p & 0x3F0u) == c->cms) {
    if ((p & 15) == 6 || (p & 15) == 7) c->cms_latch = v;
    if ((p & 15) < 4) { int k = (p & 2) >> 1; if (p & 1) c->saa_a[k] = v & 31; else { c->saa[k][c->saa_a[k]] = v; ++c->saa_n; } }
    return 1;
  }
  if ((c->has & 0x10u) && c->opl && (p == c->opl || p == c->opl + 1)) {
    if (p == c->opl) c->opl_a = v;
    else { c->opl_r[c->opl_a] = v; if (c->opl_a == 4) { if (v & 0x80) c->opl_on = 0; else if (v & 1) { c->opl_on = 1; c->opl_t = now; } } }
    return 1;
  }
  if ((c->has & 0x40u) && c->cd && (p & 0x3F0u) == c->cd) {
    if (c->unit && (p & 15) != 3) return 1;
    if ((p & 15) == 1) c->sel = v;
    if ((p & 15) == 3) c->unit = v;
    if ((p & 15) == 0) {
      /* as firmware 4.1.1 does it: cmd_n stays 7 after a command, and then an abort is
         only seen with the byte after it */
      if (c->cmd_n < 7) c->cmd[c->cmd_n++] = v;
      if (c->cmd[0] == 8) { c->cmd_n = 0; memset(c->cmd, 0, sizeof(c->cmd)); c->info_n = c->info_r = 0; pc_info(c, c->info, 0); }
      if (c->cmd_n == 7 && c->cmd[0]) { pc_command(c, now); c->cmd[0] = 0; }
      else if (c->cmd_n == 7) { c->cmd[0] = v; c->cmd_n = 1; }
    }
    return 1;
  }
  if ((c->has & 0x20u) && c->mouse && (p & 0x3F8u) == c->mouse) {
    if ((p & 7) == 4 && (v & 2) && !(c->ur[4] & 2)) { c->rx[0] = 'M'; c->rx_n = 1; c->rx_r = 0; c->rx_t = now; }
    c->ur[p & 7] = v;
    return 1;
  }
  return 0;
}
#endif

/* SPDX-License-Identifier: MIT */
/* Simulated PicoMEM (see the header).  Compiled into isa8888_backend_sim.c,
   after isa8888_vga_sim.c, whose clock it uses. */
#include "isa8888_picomem_sim.h"
#include "isa8888_crt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Offsets in the shared memory (pm_vars.asm, pm_defines.h) */
enum {
  P_MEMTST = 1, P_IRQ = 11, P_HWIRQ = 12, P_NEW_FLOPPIES = 22, P_REGS = 64, P_CONF = 82,
  P_FDD0_ATTR = P_CONF + 96, P_MEM_MAP = P_CONF + 138, P_EMS_PORT = P_CONF + 202, P_EMS_ADDR, P_FASTBOOT = P_CONF + 207, P_PMBOOT = P_CONF + 208, P_PREBOOT = P_CONF + 222,
  P_PCSTATE = P_CONF + 768, P_CMD, P_PMSTATE,
  P_IRR_NE2000 = P_PCSTATE + 6, P_PM_IRR = P_PCSTATE + 12, P_PM_ISR,
  P_PARAM = P_PCSTATE + 36, P_DISKB = 4096
};
enum { ST_READY = 0, ST_BUSY = 1, ST_NOTFOUND = 3 };
enum { PC_WAITCMD = 1, PC_CMDEND = 3 };
enum { J_NONE, J_END, J_READ, J_WRITE };

typedef struct pm_sim {
  isa8888_picomem_sim_stats st;
  uint8_t rom[16384], ram[8192];
  uint32_t base;
  uint8_t *ems, *umb;          /* 4 MB behind the page frame; RAM at D0000-EFFFF */
  uint8_t bank[4], type[64];   /* type: CMD_SetMEMType, for each 16 KB; 1 = RAM */
  uint32_t ems_port, ems_at;   /* 0 = off */
  char cfg[512];               /* its configuration file, "" = none */
  uint8_t *img;
  uint32_t img_len, spt, heads, cyls;
  uint8_t status, dl, dh, test;
  int stopped, ready;
  int job, sent, ending;       /* a command to the BIOS is out; the last one is */
  uint32_t lba, left, ofs, seg;
  uint64_t irq_done_at, next_irq_at;
} pm_sim;

static unsigned p_w(const pm_sim *p, unsigned o) { return p->ram[o] | (unsigned)p->ram[o + 1] << 8; }
static void p_setw(pm_sim *p, unsigned o, unsigned v) { p->ram[o] = (uint8_t)v; p->ram[o + 1] = (uint8_t)(v >> 8); }

static void p_int13(pm_sim *p)
{
  uint8_t *r = p->ram + P_REGS;            /* AX BX CX DX DS SI ES DI flags */
  unsigned ah = r[1], n = r[0], sec = r[4] & 63u, cyl = r[5] | (r[4] & 0xC0u) << 2, head = r[7];
  unsigned st = 0;
  p->job = J_END;
  if (r[6] != 0 || !p->img) {
    st = 0x80;
  } else if (ah == 2 || ah == 3 || ah == 4) {
    if (sec == 0 || sec > p->spt || head >= p->heads || cyl >= p->cyls || n == 0 ||
        ((cyl * p->heads + head) * p->spt + sec - 1u + n) * 512u > p->img_len) {
      st = 4;
      r[0] = 0;
    } else if (ah != 4) {
      p->lba = (cyl * p->heads + head) * p->spt + sec - 1u;
      p->left = n;
      p->ofs = p_w(p, P_REGS + 2);
      p->seg = p_w(p, P_REGS + 12);
      p->job = ah == 2 ? J_READ : J_WRITE;
    }
  } else if (ah == 8) {
    r[0] = 0;
    r[2] = p->spt == 9 ? (p->cyls == 80 ? 3 : 1) : p->spt == 15 ? 2 : 4;
    r[3] = 0;
    r[5] = (uint8_t)(p->cyls - 1);
    r[4] = (uint8_t)p->spt;
    r[7] = (uint8_t)(p->heads - 1);
    r[6] = 1;
  } else if (ah == 0x15) {
    r[1] = 1;
    r[16] &= 0xFE;
    return;
  } else if (ah != 0 && ah != 1 && ah != 0x16 && ah != 0x17 && ah != 0x18) {
    st = 1;
  }
  r[1] = (uint8_t)st;
  r[16] = (uint8_t)((r[16] & 0xFE) | (st != 0));
}

/* The Pico's other core: what it does on its own between two bus accesses. */
static void p_step(pm_sim *p)
{
  const uint64_t now = v_now(NULL);
  if (p->irq_done_at && now >= p->irq_done_at) {      /* CMD_SendIRQ: which lines did the BIOS see? */
    unsigned i, last = 0;
    for (i = 0; i < 8; ++i)
      if (p->ram[P_HWIRQ] >> i & 1) last = i;
    if (!p->ram[P_IRQ] || !(p->ram[P_HWIRQ] >> p->ram[P_IRQ] & 1)) p->ram[P_IRQ] = (uint8_t)last;
    p->st.irq = p->ram[P_IRQ];
    p->irq_done_at = 0;
    p->status = ST_READY;
  }
  if (p->ready && now >= p->next_irq_at) {
    p->next_irq_at = now + 100000u;
    if (!p->ram[P_PM_IRR] && !p->ram[P_PM_ISR]) {
      p->ram[P_IRR_NE2000] = 3 << 1;                  /* "run the network card's IRQ 3": skipped while it is masked */
      p->ram[P_PM_IRR] = 1;
      p->st.irq_requests++;
    }
  }
  if (p->job == J_NONE)
    return;
  if (!p->sent) {
    if (p->ram[P_PCSTATE] != PC_WAITCMD)
      return;
    if (p->job != J_END && p->left) {
      const unsigned dseg = (p->base + 0x4000u) >> 4;
      if (p->job == J_READ) {
        memcpy(p->ram + P_DISKB, p->img + p->lba * 512u, 512);
        p_setw(p, P_PARAM, P_DISKB); p_setw(p, P_PARAM + 2, dseg);
        p_setw(p, P_PARAM + 4, p->ofs); p_setw(p, P_PARAM + 6, p->seg);
      } else {
        p_setw(p, P_PARAM, p->ofs); p_setw(p, P_PARAM + 2, p->seg);
        p_setw(p, P_PARAM + 4, P_DISKB); p_setw(p, P_PARAM + 6, dseg);
      }
      p->ram[P_CMD] = 8;                              /* copy 512 bytes */
    } else {
      p->ram[P_CMD] = 0;                              /* no more commands */
      p->ending = 1;
    }
    p->ram[P_PMSTATE] = 1;
    p->sent = 1;
  } else if (p->ending) {
    if (p->ram[P_PCSTATE] == 0) {
      p->job = J_NONE;
      p->sent = p->ending = 0;
      p->status = ST_READY;
    }
  } else if (p->ram[P_PCSTATE] == PC_CMDEND) {
    if (p->job == J_WRITE) {
      memcpy(p->img + p->lba * 512u, p->ram + P_DISKB, 512);
      p->st.sectors_written++;
    } else {
      p->st.sectors_read++;
    }
    p->lba++; p->left--; p->ofs += 512;
    p->ram[P_PMSTATE] = 2;                            /* seen */
    p->sent = 0;
  }
}

/* The configuration table, as in PICOMEM.CFG on the card: 768 bytes. */
static int p_cfg(pm_sim *p, int save)
{
  FILE *f = p->cfg[0] ? isa8888_fopen(p->cfg, save ? "wb" : "rb") : NULL;
  size_t n;
  uint8_t t[768];
  if (!f) return -1;
  if (save) n = fwrite(p->ram + P_CONF, 1, sizeof(t), f);
  else if ((n = fread(t, 1, sizeof(t), f)) == sizeof(t)) memcpy(p->ram + P_CONF, t, sizeof(t));
  fclose(f);
  return n == sizeof(t) ? 0 : -1;
}

/* CMD_MEM_Init: the memory in the configuration table */
static void p_mem_init(pm_sim *p)
{
  static const uint16_t ports[5] = { 0, 0x268, 0x288, 0x298, 0x2A8 };
  const unsigned i = p->ram[P_EMS_PORT];
  unsigned b;
  p->ems_port = i < 5 ? ports[i] : 0;
  p->ems_at = p->ems_port ? (p->ram[P_EMS_ADDR] ? 0xE0000u : 0xD0000u) : 0;
  memset(p->bank, 0, sizeof(p->bank));
  for (b = 0; b < 64; ++b) p->type[b] = p->ram[P_MEM_MAP + b] == 1 || p->ram[P_MEM_MAP + b] == 16;
}

/* The byte of PicoMEM memory at an ISA address, NULL = nothing there. */
static uint8_t *p_at(pm_sim *p, uint32_t a, int write)
{
  const uint32_t o = a - p->base;
  if (o < 0x4000u) return write ? NULL : p->rom + o;
  if (o < 0x6000u) return p->ram + (o - 0x4000u);
  if (p->ems_at && a - p->ems_at < 0x10000u) return p->ems + ((p->bank[(a >> 14) & 3u] * 0x4000u + (a & 0x3FFFu)) & 0x3FFFFFu);
  if (a >= 0xC8000u && a < 0xF0000u && p->type[a >> 14]) return p->umb + (a - 0xC8000u);
  return NULL;
}

static void p_command(pm_sim *p, uint8_t c)
{
  if (c == 1) {                                       /* the PicoMEM's interrupt is done */
    p->ram[P_PM_ISR] = 0;
    p->st.irq_acks++;
    return;
  }
  if (c == 2 || (p->status != ST_READY && c != 0))
    return;
  p->st.commands++;
  p->status = ST_READY;
  switch (c) {
  case 0x00: p->job = J_NONE; p->sent = p->ending = 0; break;
  case 0x0B: p->ram[P_MEMTST] = p->dl; break;
  case 0x09: p->ready = 1; p->next_irq_at = v_now(NULL) + 100000u; /* fall through */
  case 0x03: p->status = ST_BUSY; p->job = J_END; break;
  case 0x30:                                          /* a pulse on each line, 36 ms in all */
    p->status = ST_BUSY;
    p->ram[P_HWIRQ] = 0;
    p->irq_done_at = v_now(NULL) + 36000u;
    break;
  case 0x31: p->ram[P_PM_IRR] = 0; break;
  case 0x62:
    p->ram[P_PARAM] = p->img ? 1 : 0;
    { static const char t[] = "   FDD0 : simulated floppy"; memcpy(p->ram + P_PARAM + 1, t, sizeof(t)); }
    break;
  case 0x61: p->ram[P_PARAM] = 0; break;              /* no USB devices */
  case 0x82: break;
  case 0x85:
    p->ram[P_FDD0_ATTR] = p->img ? 0x80 : 0;
    p->ram[P_NEW_FLOPPIES] = p->img ? 1 : 0;
    break;
  case 0x88: p->status = ST_BUSY; p_int13(p); break;
  case 0x07: p_mem_init(p); break;
  case 0x08: p->dl = p->cfg[0] && p_cfg(p, 1) != 0; break;
  case 0x06: if (p->dl < 64) p->type[p->dl] = p->dh; break;
  case 0x05: case 0x53: break;
  default: p->st.unknown_commands++; p->status = ST_NOTFOUND; break;
  }
}

static int p_rd(void *c, uint16_t port, uint8_t *b)
{
  pm_sim *p = (pm_sim *)c;
  unsigned a = port & 0x3FFu;                         /* it decodes 10 address bits */
  if (p->stopped) return -1;
  p->st.port_calls++;
  p_step(p);
  if (p->ems_port && a - p->ems_port < 8u) { *b = p->bank[a & 3u]; return 0; }
  *b = a == 0x2A0 ? p->status : a == 0x2A1 ? p->dl : a == 0x2A2 ? p->dh : a == 0x2A3 ? p->test++ : 0xFF;
  return 0;
}
static int p_wr(void *c, uint16_t port, uint8_t b)
{
  pm_sim *p = (pm_sim *)c;
  unsigned a = port & 0x3FFu;
  if (p->stopped) return -1;
  p->st.port_calls++;
  p_step(p);
  if (p->ems_port && a - p->ems_port < 4u) { p->bank[a & 3u] = b; p->st.ems_maps++; }
  else if (a == 0x2A0) p_command(p, b);
  else if (a == 0x2A1) p->dl = b;
  else if (a == 0x2A2) p->dh = b;
  return 0;
}
static int p_mem_rd(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  pm_sim *p = (pm_sim *)c;
  uint32_t i;
  if (p->stopped || !n || (a | n) % w) return -1;
  p->st.mem_calls++;
  p_step(p);
  for (i = 0; i < n; ++i) {
    const uint8_t *m = p_at(p, a + i, 0);
    d[i] = m ? *m : 0xFF;
  }
  return 0;
}
static int p_mem_wr(void *c, uint32_t a, unsigned w, const uint8_t *d, uint32_t n)
{
  pm_sim *p = (pm_sim *)c;
  uint32_t i;
  if (p->stopped || !n || (a | n) % w) return -1;
  p->st.mem_calls++;
  for (i = 0; i < n; ++i) {
    uint8_t *m = p_at(p, a + i, 1);
    if (m) *m = d[i];
  }
  p_step(p);
  return 0;
}
static void p_stop(void *c) { ((pm_sim *)c)->stopped = 1; }

int isa8888_picomem_sim_open(isa8888_backend *be, const isa8888_picomem_sim_opts *o)
{
  pm_sim *p = (pm_sim *)calloc(1, sizeof(*p));
  FILE *f;
  long n;
  if (!p) return -1;
  p->ems = (uint8_t *)malloc(0x400000u);
  p->umb = (uint8_t *)malloc(0x28000u);
  if (!p->ems || !p->umb) { free(p->ems); free(p->umb); free(p); return -1; }
  memset(p->ems, 0x5A, 0x400000u);
  memset(p->umb, 0x5A, 0x28000u);
  memset(be, 0, sizeof(*be));
  memset(p->rom, 0xFF, sizeof(p->rom));
  p->base = o->base ? o->base : 0xD0000u;
  if (o->rom && *o->rom && (f = isa8888_fopen(o->rom, "rb")) != NULL) {
    if (fread(p->rom, 1, sizeof(p->rom), f) != sizeof(p->rom)) memset(p->rom, 0xFF, sizeof(p->rom));
    fclose(f);
  }
  if (o->floppy && *o->floppy && (f = isa8888_fopen(o->floppy, "rb")) != NULL) {
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    p->heads = 2;
    p->cyls = n == 368640 ? 40 : 80;
    p->spt = n == 368640 || n == 737280 ? 9 : n == 1228800 ? 15 : n == 1474560 ? 18 : 0;
    if (p->spt && (p->img = (uint8_t *)malloc((size_t)n)) != NULL &&
        fread(p->img, 1, (size_t)n, f) != (size_t)n) { free(p->img); p->img = NULL; }
    if (p->img) p->img_len = (uint32_t)n;
    fclose(f);
  }
  p->ram[0] = 0x12;                                   /* "the Pico is there" */
  p->ram[4] = 8;                                      /* MB of extra RAM */
  p->ram[6] = p->ram[8] = 0xFF;                       /* no USB, no Wi-Fi */
  p->ram[P_CONF + 102] = 0xAA;
  p->ram[P_CONF + 103] = 1;
  p->ram[P_FASTBOOT] = p->ram[P_PMBOOT] = 1;
  if (o->config && strlen(o->config) < sizeof(p->cfg)) memcpy(p->cfg, o->config, strlen(o->config) + 1u);
  if (p_cfg(p, 0) != 0) p->ram[7] = 0xFD;             /* none: the BIOS starts from its defaults */
  be->ctx = p;
  be->port_read = p_rd;
  be->port_write = p_wr;
  be->mem_read = p_mem_rd;
  be->mem_write = p_mem_wr;
  be->now_us = v_now;
  be->sleep_ms = v_sleep;
  be->stop_all = p_stop;
  return 0;
}

void isa8888_picomem_sim_get_stats(const isa8888_backend *be, isa8888_picomem_sim_stats *st)
{
  *st = ((const pm_sim *)be->ctx)->st;
}

void isa8888_picomem_sim_close(isa8888_backend *be)
{
  pm_sim *p = be ? (pm_sim *)be->ctx : NULL;
  if (!p) return;
  free(p->ems);
  free(p->umb);
  free(p->img);
  free(p);
  be->ctx = NULL;
}

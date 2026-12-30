/* SPDX-License-Identifier: MIT */
/*
 * it8tsr.h - what the resident real-mode drivers for the ISA8888 (fd8888,
 * ne8888, hd8888) have in common: the clock, port and config access, finding an
 * ISA8888 that `it8dos setup` has set up, turns with the other drivers
 * (it8share.h), a stack of their own.
 *
 * For a program of one source file: it includes this after dos_it8888.h,
 * core's it8888_cfg.c, pci_path.c and setup.c.  Build it with -s: the resident
 * part runs on other stacks.  What does not stay in memory: it8trans.h.
 *
 * What a program does without, it says before the include:
 *   IT8TSR_NO_CARD    it touches no card (rd8888)
 *   IT8TSR_NO_TURNS   it has the ISA8888 for itself and does not unload (pg8888)
 *   IT8TSR_OWN_FIND   it finds its ISA8888 itself (hd8888, id8888)
 *
 * IT8TSR_HW: a file with hw_in8() and so on for a simulated card.  It defines
 * IT8TSR_CFG if it has cfg_rd32() too, IT8TSR_NO_PCI if nothing has to be found,
 * IT8TSR_NO_CFG if there is no config access at all.
 */
#ifndef IT8TSR_H
#define IT8TSR_H

#include <stdlib.h>
#include <string.h>

#define BDA_TICKS   ((volatile u32 IT8_FAR *)MK_FP(0x40, 0x6C))

static u32 tsc_mult;                  /* microseconds = TSC * tsc_mult >> 32 */
#if !defined(IT8TSR_NO_CARD) && !defined(IT8TSR_NO_TURNS)
static int stopped;                   /* an access was slow: no more of them */
#endif

/* ---- the clock: the CPU's time stamp counter.  Games reprogram the timer
   chip, so the resident part does not use it. ---- */

extern void rdtsc_to(u32 IT8_FAR *lohi);
#pragma aux rdtsc_to = \
  ".586" \
  "push eax" \
  "push edx" \
  "rdtsc" \
  "mov es:[di],eax" \
  "mov es:[di+4],edx" \
  "pop edx" \
  "pop eax" \
  parm [es di];

/* CPUID there and it says TSC? */
extern int cpu_has_tsc(void);
#pragma aux cpu_has_tsc = \
  ".586" \
  "pushfd" \
  "pop eax" \
  "mov ecx,eax" \
  "xor eax,200000h" \
  "push eax" \
  "popfd" \
  "pushfd" \
  "pop eax" \
  "push ecx" \
  "popfd" \
  "xor eax,ecx" \
  "test eax,200000h" \
  "mov ax,0" \
  "jz none" \
  "mov eax,1" \
  "cpuid" \
  "mov ax,dx" \
  "shr ax,4" \
  "and ax,1" \
  "none:" \
  value [ax] modify [bx cx dx];

#ifndef IT8TSR_NO_CARD
static u32 now32(void) {
  u32 t[2];
  rdtsc_to(t);
  return t[1] * tsc_mult + (u32)(((uint64_t)t[0] * tsc_mult) >> 32);
}
#endif

static u32 tsc_low(void) {
  u32 t[2];
  rdtsc_to(t);
  return t[0];
}

static void wait_tick(void) {
  u32 t = *BDA_TICKS;
  while (*BDA_TICKS == t) {
  }
}

/* 4 BIOS ticks are 219701 us.  Two measurements must agree within 1%. */
static int clock_start(void) {
  u32 d[2], a, i, tries;
  if (!cpu_has_tsc())
    return 0;
  for (tries = 0; tries < 3u; ++tries) {
    wait_tick();
    for (i = 0; i < 2u; ++i) {
      a = tsc_low();
      wait_tick(); wait_tick(); wait_tick(); wait_tick();
      d[i] = tsc_low() - a;
    }
    a = d[0] > d[1] ? d[0] - d[1] : d[1] - d[0];
    if (a < d[0] / 100u && d[0] > 1000000ul) {
      tsc_mult = (u32)(((uint64_t)219701ul << 32) / d[0]);
      return 1;
    }
  }
  return 0;
}

#ifdef IT8TSR_HW
#include IT8TSR_HW
#else
u16 it8_alias = 0x8000u;
#define hw_in8(p) ((u8)inp(p))
#define hw_out8(p, v) ((void)outp((p), (v)))
#define hw_in16(p) ((u16)inpw(p))
#define hw_out16(p, v) ((void)outpw((p), (v)))
extern u32 hw_in32(unsigned port);
#pragma aux hw_in32 = ".386" "in eax,dx" "mov edx,eax" "shr edx,16" parm [dx] value [dx ax];
extern void hw_out32(unsigned port, u32 v);
#pragma aux hw_out32 = ".386" "shl ecx,16" "mov cx,ax" "mov eax,ecx" "out dx,eax" parm [dx] [cx ax] modify [ax cx];
#endif

extern unsigned irq_off(void);
#pragma aux irq_off = "pushf" "pop ax" "cli" value [ax];
extern void irq_back(unsigned fl);
#pragma aux irq_back = "push ax" "popf" parm [ax];

#if !defined(IT8TSR_NO_CARD) && !defined(IT8TSR_NO_CFG)
static u8 bus, dev, fn;               /* the IT8888 */

static u32 cfg_addr(u8 b, u8 d, u8 fun, u8 off) {
  return 0x80000000ul | ((u32)b << 16) | ((u32)d << 11) | ((u32)fun << 8) | (off & 0xFCu);
}

/* The program this interrupted may be between its own CF8h and CFCh. */
#ifndef IT8TSR_CFG
static u32 cfg_rd32(u8 b, u8 d, u8 fun, u8 off) {
  unsigned fl = irq_off();
  u32 keep = hw_in32(0xCF8), v;
  hw_out32(0xCF8, cfg_addr(b, d, fun, off));
  v = hw_in32(0xCFC);
  hw_out32(0xCF8, keep);
  irq_back(fl);
  return v;
}
#endif
#endif

#ifndef IT8TSR_NO_CARD
/* ---- the other drivers on this ISA8888 (it8share.h) ---- */

#define IT8SH_FAR IT8_FAR
typedef volatile struct it8_share IT8_FAR *it8sh_t;
#define it8sh_tsc tsc_low
#ifdef IT8TSR_NO_TURNS
#define IT8SH_NO_TURNS
#endif
#include "it8share.h"
#endif

static void say(const char *m) {
  unsigned n;
  (void)_dos_write(1, m, strlen(m), &n);
}
#ifndef IT8TSR_NO_TURNS
static void say_n(const char *m, u32 v, int base) {
  char b[12];
  say(m);
  say(ultoa(v, b, base));
}

/* Out of memory: every block of the program `psp`. */
static void free_program(u16 psp) {
  union REGS o;
  struct SREGS s;
  u16 m;
  o.h.ah = 0x52;
  int86x(0x21, &o, &o, &s);
  m = *(u16 IT8_FAR *)MK_FP(s.es, o.x.bx - 2);
  for (;;) {
    u8 IT8_FAR *h = (u8 IT8_FAR *)MK_FP(m, 0);
    u8 kind = h[0];
    u16 own = *(u16 IT8_FAR *)(h + 1), size = *(u16 IT8_FAR *)(h + 3);
    if (kind != 'M' && kind != 'Z')
      break;
    if (own == psp)
      _dos_freemem(m + 1u);
    if (kind == 'Z')
      break;
    m += size + 1u;
  }
}
#endif

#if !defined(IT8TSR_NO_PCI) && !defined(IT8TSR_NO_CARD)
static int path_rd(void *c, uint8_t b, uint8_t d, uint8_t fun, uint8_t off, uint32_t *v) {
  (void)c;
  *v = cfg_rd32(b, d, fun, off);
  return 1;
}

/* The next IT8888 behind bus, dev, fn. */
static int next_it8888(void) {
  unsigned b = bus, d = dev, fun = (u8)(fn + 1u);
  u32 v;
  for (; b < 256u; ++b, d = 0)
    for (; d < 32u; ++d, fun = 0)
      for (; fun < 8u; ++fun) {
        v = cfg_rd32((u8)b, (u8)d, (u8)fun, 0);
        if (v == 0x88881283ul) {
          bus = (u8)b;
          dev = (u8)d;
          fn = (u8)fun;
          return 1;
        }
        if (fun == 0 && (v == 0xFFFFFFFFul || v == 0 || !(cfg_rd32((u8)b, (u8)d, 0, 0x0C) & 0x00800000ul)))
          break;
      }
  return 0;
}

static int su_rd(void *c, uint8_t off, uint32_t *v) { (void)c; *v = cfg_rd32(bus, dev, fn, off); return 0; }

/* `it8dos setup` ran this boot, and the bridges pass the port block.  Reads only. */
static int is_set_up(void) {
  isa8888_setup_ops op;
  isa8888_pci_node n[ISA8888_PATH_MAX];
  isa8888_bridge_plan pl;
  unsigned up = 0, i;
  int pgus;
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  if (isa8888_setup_state(&op, it8_alias, &pgus) != ISA8888_SETUP_READY || (cfg_rd32(bus, dev, fn, 4) & 7u) != 7u)
    return 0;
  if (bus && !isa8888_path_walk(path_rd, NULL, 0, bus, n, ISA8888_PATH_MAX, &up))
    return 0;
  for (i = 0; i < up; ++i) {
#define CR(off) cfg_rd32(n[i].bus, n[i].dev, n[i].fn, off)
    isa8888_path_bridge_plan(&n[i], CR(0x04), CR(0x1C), CR(0x30), CR(0x3C), (u8)CR(0x40), it8_alias,
                             (u32)it8_alias + 0xFFFul, &pl);
#undef CR
    if (pl.flags)
      return 0;
  }
  return 1;
}

#ifndef IT8TSR_OWN_FIND
/* The IT8888 that has the port block it8_alias.  Says so and returns 0 if there is none. */
static int find_it8888(void) {
  int any = 0;
  bus = dev = 0;
  fn = 0xFF;
  while (next_it8888()) {
    any = 1;
    if (is_set_up())
      return 1;
  }
  say(any ? "The card is not set up in this boot. Run it8dos setup first.\r\n" : "No IT8888 on the PCI bus.\r\n");
  return 0;
}
#endif
#endif

#ifndef IT8TSR_NO_CARD
/* Memory from the end of what is free: a block behind this program would leave a
   hole when the program goes resident and gives its last part back. */
static int alloc_top(unsigned paras, unsigned *seg) {
  union REGS q;
  unsigned old;
  int rc;
  q.x.ax = 0x5800;
  int86(0x21, &q, &q);
  old = q.x.ax;
  q.x.ax = 0x5801;
  q.x.bx = 2;                          /* the last that fits, below 640 KB */
  int86(0x21, &q, &q);
  rc = _dos_allocmem(paras, seg) != 0;
  q.x.ax = 0x5801;
  q.x.bx = old;
  int86(0x21, &q, &q);
  return rc;
}

/* The block of an older driver (it8share.h). */
static int share_find(void) {
  union REGS o;
  struct SREGS s;
  unsigned m;
  o.h.ah = 0x52;
  int86x(0x21, &o, &o, &s);
  m = *(u16 IT8_FAR *)MK_FP(s.es, o.x.bx - 2);
  for (;;) {
    u8 IT8_FAR *h = (u8 IT8_FAR *)MK_FP(m, 0);
    if (h[0] != 'M' && h[0] != 'Z')
      break;
    if (*(u16 IT8_FAR *)(h + 1) == IT8SH_OWNER && !_fmemcmp(h + 8, IT8SH_NAME, 8) && !_fmemcmp(h + 16, IT8SH_NAME, 8)) {
      sh = (it8sh_t)(h + 16);
      return 1;
    }
    if (h[0] == 'Z')
      break;
    m += *(u16 IT8_FAR *)(h + 3) + 1u;
  }
  return 0;
}

#ifndef IT8TSR_NO_TURNS
/* `id8888 /boot` started the PC from a disk behind this ISA8888?  That disk works inside the
   BIOS's INT 13h and has not seen the block yet: from now on it takes turns too. */
static void share_disk(void) {
  union REGS q;
  q.x.ax = 0x8813;
  q.x.bx = 0x4449;
  q.x.cx = FP_SEG(sh);
  q.x.si = FP_OFF(sh);
  q.x.dx = 0x80;
  int86(0x13, &q, &q);
}

/* That one, or a new one. */
static int share_open(void) {
  unsigned m, i;
  if (share_find()) {
    if (sh->version != IT8SH_VERSION)
      return 0;
    share_disk();
    return 1;
  }
  if (alloc_top(IT8SH_PARAS, &m) != 0)
    return 0;
  {
    u8 IT8_FAR *h = (u8 IT8_FAR *)MK_FP(m - 1u, 0);
    *(u16 IT8_FAR *)(h + 1) = IT8SH_OWNER;
    for (i = 0; i < 8u; ++i)
      h[8 + i] = (u8)IT8SH_NAME[i];
  }
  sh = (it8sh_t)MK_FP(m, 0);
  it8sh_init(tsc_mult);
  share_disk();
  return 1;
}

/* gus8888 from before it8share.h would use the card at the same time. */
static int old_gus8888(void) {
  union REGS q;
  struct SREGS s;
  memset(&s, 0, sizeof s);
  q.x.ax = 0xD888;
  int86x(0x2F, &q, &q, &s);
  return q.x.ax == 0x3847 && *(u32 IT8_FAR *)MK_FP(s.es, 24) < 4ul;
}

#if !defined(IT8TSR_OWN_FIND) || !defined(IT8TSR_NO_CFG)   /* a simulated disk card has none next to it */
/* The PicoGFX driver (pg8888) works from another CPU core and takes no turns. */
static int pg8888_here(void) {
  union REGS q;
  struct SREGS s;
  memset(&s, 0, sizeof s);
  q.x.ax = 0xD889;
  int86x(0x2F, &q, &q, &s);
  if (q.x.ax != 0x5047)
    return 0;
  say("pg8888 has this ISA8888 for itself. Restart the PC without it.\r\n");
  return 1;
}
#endif
#endif
#endif

/* Call fp on the resident stack; all registers, their upper halves too, come
   back as they were. */
extern void on_stack(void (__far *fp)(void), unsigned sp_new);
#pragma aux on_stack = \
  ".386" \
  "pushad" \
  "push fs" \
  "push gs" \
  "push es" \
  "mov cx,ss" \
  "mov si,sp" \
  "mov di,ds" \
  "cli" \
  "mov ss,di" \
  "mov sp,bx" \
  "push cx" \
  "push si" \
  "push dx" \
  "push ax" \
  "cld" \
  "mov bp,sp" \
  "call dword ptr [bp]" \
  "add sp,4" \
  "pop si" \
  "pop cx" \
  "cli" \
  "mov ss,cx" \
  "mov sp,si" \
  "pop es" \
  "pop gs" \
  "pop fs" \
  "popad" \
  parm [dx ax] [bx];
#endif

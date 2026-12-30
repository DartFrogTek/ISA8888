/* SPDX-License-Identifier: MIT */
/*
 * pg8888 - a PicoGFX on the ISA8888 as a second monitor for real DOS: it shows
 * what the PC's own monitor shows, the prompt and games.
 *
 *   it8dos setup      once per boot
 *   pg8888            from now on, until the PC restarts
 *   pg8888 /s         what it did so far
 *   pg8888 /off /on   no picture for a while, and again
 *
 * DOS uses one of the CPU's cores.  This program starts another one and gives it
 * a program of its own (pg_core.c), which looks at the video card, packs what
 * changed and sends it.  Games run on as if it was not there.  What stays below
 * 1 MB are the few interrupts of pg_res.asm.
 *
 * This file only loads and shows: nothing of it stays.  The other core's program
 * is appended to this .exe and goes to memory above 1 MB: from the XMS driver if
 * there is one, else from the end of what the BIOS reports, which then reports
 * less.
 *
 * PG_QEMU: QEMU with a simulated PicoGFX at 2A0h and no IT8888.
 */
#include "../it8dos/dos_it8888.h"

#include <io.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../core/hw/it8888_cfg.c"
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#ifdef PG_QEMU
#define IT8TSR_NO_PCI
#endif
#define IT8TSR_NO_TURNS
#include "../it8dos/it8tsr.h"
#include "pg_mail.h"

/* pg_res.asm */
extern u8 __far res_start[], __far res_end[], __far res_idle[], __far res_70[], __far res_10[], __far res_15[], __far res_2f[];
extern u32 __far res_old70, __far res_old10, __far res_old15, __far res_old2f, __far res_limit;
extern u8 __far res_rtc[], __far tram_start[], __far tram_end[];
extern u16 __far tram_mail, __far tram_idle[2], __far tram_gdtr[3], __far tram_entry[3];
extern void __far flat_put(u32 to, const void __far *from, u16 n);
extern void __far flat_get(u32 from, void __far *to, u16 n);
extern void __far flat_put32(u32 to, u32 v);
extern u32 __far flat_get32(u32 from);
extern int __far bios_e820(u32 __far *next, void __far *entry);
#pragma aux bios_e820 "*_" parm [dx ax] [cx bx] value [ax] modify [bx cx dx];
#pragma aux flat_put parm [dx ax] [cx bx] [si] modify exact [ax];
#pragma aux flat_get parm [dx ax] [cx bx] [si] modify exact [ax];
#pragma aux flat_put32 parm [dx ax] [cx bx] modify exact [ax];
#pragma aux flat_get32 parm [dx ax] value [dx ax] modify exact [ax dx];
#pragma aux res_start "*_"
#pragma aux res_end "*_"
#pragma aux res_idle "*_"
#pragma aux res_70 "*_"
#pragma aux res_10 "*_"
#pragma aux res_15 "*_"
#pragma aux res_2f "*_"
#pragma aux res_rtc "*_"
#pragma aux res_old70 "*_"
#pragma aux res_old10 "*_"
#pragma aux res_old15 "*_"
#pragma aux res_old2f "*_"
#pragma aux res_limit "*_"
#pragma aux tram_start "*_"
#pragma aux tram_end "*_"
#pragma aux tram_mail "*_"
#pragma aux tram_idle "*_"
#pragma aux tram_gdtr "*_"
#pragma aux tram_entry "*_"

extern unsigned msw(void);
#pragma aux msw = ".286" "smsw ax" value [ax];
extern u32 cpuid1_b(void);
#pragma aux cpuid1_b = ".586" "mov eax,1" "cpuid" "mov ax,bx" "shr ebx,16" "mov dx,bx" value [dx ax] modify [bx cx];
extern u32 cpuid1_d(void);
#pragma aux cpuid1_d = ".586" "mov eax,1" "cpuid" "mov ax,dx" "shr edx,16" value [dx ax] modify [bx cx];
extern u32 apic_msr(void);              /* the low half: where, and how it runs */
#pragma aux apic_msr = ".586" "mov ecx,1Bh" "rdmsr" "mov edx,eax" "shr edx,16" value [dx ax] modify [cx];

typedef volatile pg_mail __far *mail_t;
static mail_t m;
static u32 where, need;                 /* the other core's memory */
static u32 xms;                         /* the XMS driver */
static u16 xms_handle;
static int hidden;                      /* the BIOS has to report less */

static u16 xms_ax, xms_bx, xms_dx;
static int xms_do(u8 fn_, u16 dx) {     /* 1 = good; xms_bx, xms_dx */
  u32 e = xms;
  u16 a = (u16)fn_ << 8, b = 0, d = dx;
  __asm {
    mov ax, a
    mov bx, b
    mov dx, d
    call dword ptr e
    mov a, ax
    mov b, bx
    mov d, dx
  }
  xms_ax = a; xms_bx = b; xms_dx = d;
  return a == 1;
}

/* ---- memory above 1 MB ---- */

static int get_xms(void) {
  union REGS o;
  struct SREGS s;
  memset(&s, 0, sizeof s);
  o.x.ax = 0x4300;
  int86x(0x2F, &o, &o, &s);
  if (o.h.al != 0x80)
    return 0;
  o.x.ax = 0x4310;
  int86x(0x2F, &o, &o, &s);
  xms = (u32)MK_FP(s.es, o.x.bx);
  return 1;
}

typedef struct e820 { u32 at, at_hi, n, n_hi, kind; } e820;

static int bios_memory(void) {
  static e820 e;
  static u32 next;
  u32 best = 0;
  unsigned tries;
  for (tries = 0; tries < 200u && bios_e820(&next, &e); ++tries) {
    if (e.kind == 1ul && !e.at_hi && !e.n_hi && e.at >= 0x100000ul && e.n > need + 0x200000ul) {
      u32 a = (e.at + e.n - need) & ~0x1FFFFFul;
      if (a > e.at && a > best)
        best = a;
    }
    if (!next)
      break;
  }
  where = best;
  return best >= 0x1000000ul;
}

static int get_memory(void) {
  if (get_xms()) {
    if (!xms_do(9, (u16)(need / 1024ul + 4ul)))
      return 0;
    xms_handle = xms_dx;
    if (!xms_do(0x0C, xms_handle))
      return 0;
    where = ((u32)xms_dx << 16 | xms_bx) + 4095ul & ~4095ul;
    xms_do(5, 0);                       /* address line 20 stays on */
    return 1;
  }
  if (!bios_memory())
    return 0;
  hidden = 1;
  {
    union REGS q;
    q.x.ax = 0x2401;                    /* line 20 on */
    int86(0x15, &q, &q);
    outp(0x92, (inp(0x92) | 2) & 0xFE);
  }
  return 1;
}
static void give_back(void) {
  if (xms_handle) {
    xms_do(0x0D, xms_handle);
    xms_do(0x0A, xms_handle);
  }
}

/* ---- the other core's program ---- */

static u32 lin(const volatile void __far *p) { return ((u32)FP_SEG(p) << 4) + FP_OFF(p); }

static int img = -1;
static u32 head[4];                     /* 'PGAP', memory, end of what is in the file, start */

static int image_open(const char *self) {
  u16 h[3];
  unsigned n;
  long at;
  img = open(self, O_RDONLY | O_BINARY);
  if (img < 0 || read(img, h, 6) != 6)
    return 0;
  at = (long)h[2] * 512l - (h[1] ? 512l - h[1] : 0);
  if (lseek(img, at, SEEK_SET) != at)
    return 0;
  n = read(img, head, sizeof head);
  if (n != sizeof head || head[0] != 0x50414750ul)
    return 0;
  lseek(img, at, SEEK_SET);
  need = (head[1] + 4095ul & ~4095ul) + 4096ul;
  return 1;
}

static void put_desc(u32 at, u16 kind) {
  u16 d[4];
  d[0] = 0xFFFF;
  d[1] = (u16)where;
  d[2] = (u16)((where >> 16 & 0xFFu) | (kind & 0xFFu) << 8);
  d[3] = (u16)(0xCFu | (where >> 24) << 8);
  flat_put(at, d, 8);
}

static int image_load(void) {
  static u8 b[4096];
  u32 to = where;
  int n;
  while ((n = read(img, b, sizeof b)) > 0) {
    flat_put(to, b, (u16)n);
    to += (u32)n;
  }
  close(img);
  if (flat_get32(where) != 0x50414750ul || flat_get32(where + 12ul) != head[3])
    return 0;
  put_desc(where + 40ul, 0x9B);
  put_desc(where + 48ul, 0x93);
  flat_put32(where + 16ul, lin(m) - where);
  return 1;
}

/* The BIOS's 8 by 8 characters, for text. */
static void font_load(void) {
  union REGPACK r;
  unsigned i;
  for (i = 0; i < 2u; ++i) {
    memset(&r, 0, sizeof r);
    r.w.ax = 0x1130;
    r.w.bx = i ? 0x0400 : 0x0300;       /* 128-255, 0-127 */
    intr(0x10, &r);
    flat_put(m->font + (i ? 1024ul : 0), MK_FP(r.w.es, r.w.bp), 1024);
  }
}

/* ---- the resident block ---- */

static int res_load(void) {
  unsigned seg, paras = (unsigned)((FP_OFF(res_end) + 15u) >> 4);
  if (FP_OFF(res_start) != 0 || alloc_top(paras, &seg) != 0)
    return 0;
  *(u16 __far *)MK_FP(seg - 1u, 1) = 8;  /* DOS itself: it outlives this program */
  _fmemcpy(MK_FP(seg - 1u, 8), "PG8888\0\0", 8);
  _fmemcpy(MK_FP(seg, 0), MK_FP(FP_SEG(res_start), 0), paras * 16u);
  m = (mail_t)MK_FP(seg, 0);
  return 1;
}
#define RES(x) (*(u32 __far *)MK_FP(FP_SEG(m), FP_OFF(&(x))))
static void hook(unsigned n, u8 __far *fn_, u32 __far *old) {
  *(u32 __far *)MK_FP(FP_SEG(m), FP_OFF(old)) = (u32)_dos_getvect(n);
  _dos_setvect(n, (void (__interrupt __far *)())MK_FP(FP_SEG(m), FP_OFF(fn_)));
}

/* ---- start it ---- */

static void sleep_us(u32 n) {
  const u32 t = now32();
  while (now32() - t < n) {
  }
}
static void ipi(u32 apic, u32 v) {
  const u32 t = now32();
  flat_put32(apic + 0x310ul, 0);
  flat_put32(apic + 0x300ul, v);
  while ((flat_get32(apic + 0x300ul) & 0x1000ul) && now32() - t < 100000ul) {
  }
}
#define ALL_OTHERS 0xC0000ul

static int core_start(u32 apic) {
  unsigned seg, pass;
  u8 __far *t;
  if (_dos_allocmem(0x200, &seg) != 0)
    return 0;
  seg = (seg + 0xFFu) & 0xFF00u;         /* a 4 KB page */
  tram_mail = FP_SEG(m);
  tram_idle[0] = FP_OFF(res_idle);
  tram_idle[1] = FP_SEG(m);
  *(u32 __far *)&tram_gdtr[1] = where + 32ul;
  *(u32 __far *)&tram_entry[0] = head[3];
  t = (u8 __far *)MK_FP(seg, 0);
  /* the linker has it behind the resident part, and there it stays: a jump first */
  t[0] = 0xE9;
  *(u16 __far *)(t + 1) = FP_OFF(tram_start) - 3u;
  _fmemcpy(t + FP_OFF(tram_start), tram_start, FP_OFF(tram_end) - FP_OFF(tram_start));
  for (pass = 0; pass < 2u; ++pass) {
    m->sibling = (u8)pass;
    ipi(apic, ALL_OTHERS | 0x4500ul);
    sleep_us(10000ul);
    ipi(apic, ALL_OTHERS | 0x4600ul | seg >> 8);
    sleep_us(200ul);
    if (!m->taken)
      ipi(apic, ALL_OTHERS | 0x4600ul | seg >> 8);
    sleep_us(100000ul);
    if (m->taken)
      return 1;
  }
  return 0;
}

/* ---- show ---- */

static const char *const kinds[] = { "nothing yet", "text", "CGA, 4 colors", "CGA, 2 colors", "16 colors", "256 colors", "256 colors in planes", "VESA, 256 colors" };

static void why(void) {
  static const char *const w[] = {
      "", "No PicoGFX answers at 2A0h. Is it plugged in, and did it8dos setup run?", "The PicoGUS needs firmware build 8 or later.",
      "The card does not answer a command.", "The Pico Plus 2 does not answer.", "The Pico Plus 2 needs firmware v0.9 or later.",
      "The speed between the card's two boards cannot be set." };
  if (m->state == PG_SLOW)
    printf("One access to the card took %lu us (port %lX). It is not used any more:\nswitch the PC off at the wall for 30 seconds.\n", m->slow_us, m->slow_port);
  else if (m->state == PG_CRASHED)
    printf("The second core stopped: exception %lu at %lX. Please report this. DOS runs on.\n", m->fault - 1ul, m->fault_at);
  else if (m->state == PG_LOST)
    printf("The card gave no good answer five times in a row, so the picture stopped.\n");
  else
    printf("%s\n", w[m->why <= PG_NO_SPEED ? m->why : 0]);
}

static int show(void) {
  const u32 n = m->shown ? m->shown : 1ul;
  const u32 a = m->read_ms * 10ul / n, b = m->pack_ms * 10ul / n, c = m->bus_ms * 10ul / n;
  if (m->state != PG_RUNS)
    why();
  else if (m->off)
    printf("Off. pg8888 /on switches it on.\n");
  printf("pg8888: %lu pictures, %lu bytes and %lu.%lu ms each: reading %lu.%lu, packing %lu.%lu, ISA bus %lu.%lu\n", m->shown,
         m->bytes / n, (a + b + c) / 10ul, (a + b + c) % 10ul, a / 10ul, a % 10ul, b / 10ul, b % 10ul, c / 10ul, c % 10ul);
  printf("Errors %lu, sent twice %lu, link speed %lu, slowest access %lu us\n", m->errors, m->resent, m->speed, m->max_us);
  printf("Mode: %s, %lu x %lu", kinds[m->kind <= PG_K_VESA ? m->kind : 0], m->w, m->h);
  if (m->not_shown)
    printf(". Not shown: VESA mode %lXh", m->not_shown);
  printf("\nCPU core %lu (DOS: %lu). Held DOS still %lu times, without it %lu, clock %lu\n", m->my_id, m->first_id, m->holds, m->alone, m->ticks);
  printf("Video memory, 16 KB: %lu us, by 16 bytes %lu us (%s)\n", m->read4_us, m->read16_us, m->wide ? "used" : "not used");
  return m->state == PG_RUNS && !m->errors ? 0 : 2;
}

static int resident(void) {
  union REGS o;
  struct SREGS s;
  memset(&s, 0, sizeof s);
  o.x.ax = PG_MULTIPLEX;
  int86x(0x2F, &o, &o, &s);
  if (o.x.ax != PG_ANSWER)
    return 0;
  m = (mail_t)MK_FP(s.es, 0);
  return _fmemcmp((const void __far *)m, PG_MAIL_ID, 8) == 0;
}

int main(int argc, char **argv) {
  const char *a = getenv("IT8ALIAS");
  u32 apic, t;
  int i;
  if (a && *a)
    it8_alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  i = resident();
  if (argc > 1) {
    const int on = !stricmp(argv[1], "/on"), off = !stricmp(argv[1], "/off");
    if (!on && !off && stricmp(argv[1], "/s")) {
      printf("pg8888: a PicoGFX on the ISA8888 shows what the monitor shows\n"
             "  it8dos setup  first, once after the PC was switched on\n"
             "  pg8888        load it. Before JEMMEX or EMM386, if you use one\n"
             "  pg8888 /s     what it did so far\n"
             "  pg8888 /off   no picture, /on again\n");
      return strcmp(argv[1], "/?") ? 1 : 0;
    }
    if (!i) {
      printf("pg8888 is not loaded.\n");
      return 1;
    }
    if (on || off) {
      m->off = (u8)off;
      return 0;
    }
    return show();
  }
  if (i) {
    printf("pg8888 is loaded already.\n");
    return 0;
  }
  if (msw() & 1u) {
    printf("A memory manager (JEMMEX, EMM386) is loaded. Load pg8888 before it.\n");
    return 1;
  }
  if (!cpu_has_tsc() || (cpuid1_d() & 0x220ul) != 0x220ul) {
    printf("This CPU has no second core that DOS could start.\n");
    return 1;
  }
  t = apic_msr();
  if (!(t & 0x800ul) || (t & 0x400ul)) {
    printf("The CPU's interrupt controller is %s. Nothing was changed.\n", t & 0x400ul ? "in x2APIC mode" : "off");
    return 1;
  }
  apic = t & 0xFFFFF000ul;
  if (!clock_start()) {
    printf("The CPU's clock counter does not work here. Nothing was changed.\n");
    return 1;
  }
#ifndef PG_QEMU
  if (!find_it8888())
    return 1;
#endif
  if (share_find()) {
    if (sh->stopped) {
      printf("The card took too long to answer before. Power off at the wall for 30 seconds.\n");
      return 1;
    }
    if (sh->gus || sh->guard || sh->net_port) {
      printf("gus8888, fd8888 or ne8888 is loaded. pg8888 needs the ISA8888 for itself.\n");
      return 1;
    }
  }
  if (!image_open(argv[0])) {
    printf("%s cannot be read, or is not complete.\n", argv[0]);
    return 1;
  }
  if (!get_memory() || !res_load()) {
    printf("Not enough memory.\n");
    return 1;
  }
  m->us_mult = tsc_mult;
  m->hold = (u32)(((uint64_t)20000ul << 32) / tsc_mult);
  m->first_id = cpuid1_b() >> 24;
#ifdef PG_QEMU
  m->port = 0x2A0ul;
#else
  m->port = (u32)it8_alias + 0x6A0ul;
#endif
  m->font = where + need - 4096ul;
  if (!image_load()) {
    printf("Memory at %lXh does not hold what is written there.\n", where);
    goto undo;
  }
  font_load();
  i = core_start(apic);
  t = now32();
  while (i && m->state == PG_START && now32() - t < 5000000ul) {
  }
  if (!i || m->state != PG_RUNS) {
    if (!i)
      printf("No other CPU core started.\n");
    else if (m->state == PG_START)
      printf("The second core started but does not answer.\n");
    else
      why();
    ipi(apic, ALL_OTHERS | 0x4500ul);   /* back to how the BIOS left them */
    sleep_us(10000ul);
    goto undo;
  }
  if (hidden) {
    RES(res_limit) = where;
    hook(0x15, res_15, &res_old15);
  }
  hook(0x2F, res_2f, &res_old2f);
  hook(0x10, res_10, &res_old10);
  hook(0x70, res_70, &res_old70);
  ((void (__far *)(void))MK_FP(FP_SEG(m), FP_OFF(res_rtc)))();
  printf("The PicoGFX on the ISA8888 shows this screen now. CPU core %lu does the work.\n"
         "pg8888 uses %u bytes below 1 MB and %lu KB above.\n", m->my_id, FP_OFF(res_end), need / 1024ul);
  return 0;
undo:
  _dos_freemem(FP_SEG(m));
  give_back();
  return 1;
}

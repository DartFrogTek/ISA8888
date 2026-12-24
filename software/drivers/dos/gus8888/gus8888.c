/* SPDX-License-Identifier: MIT */
/*
 * gus8888 - a sound card behind the ISA8888 (a Gravis UltraSound or a PicoGUS
 * in GUS mode) for games on real DOS, a resident program.
 *
 *   it8dos setup            once per boot
 *   gus8888                 load it (gusload.bat loads what it needs first)
 *   gus8888 /s              what it did so far
 *
 * A game talks to a GUS at 240h, to the PC's DMA chip, and waits for IRQ 5.
 * The card is at 8240h, its DMA goes through the IT8888, and its interrupt
 * line is not connected.  This program sits between: it catches the port
 * accesses and gives the game the interrupt.
 *
 *   protected-mode games: HDPMI32i calls us for a caught port (its vendor
 *                         API, functions 6, 8 and 9);
 *   real-mode games:      Jemm with QPIEMU.DLL calls us through the QPI
 *                         (functions 1A06h-1A0Ah), if it is loaded.
 *
 * The rest is core code, the same as in DOSBox-X: cards/isa8888_bridge.c on
 * hw/service_hw.c, with cards/isa8888_dosfront.c as the PC around them.
 *
 * The time comes from the clock chip's periodic interrupt (IRQ 8, 1024 a
 * second), which games leave alone, and from the CPU's time stamp counter.
 *
 * Everything here runs with interrupts off, on stacks of gus_pm.asm.  One bus
 * access of 20 ms or more stops all card access until the PC is powered off.
 *
 * GUS_SIM (build_watcom.bat sim): gus8888s.exe, for DOSBox-X: its own emulated GUS at
 * 260h is the card (gus8888_sim.c).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../core/include/isa8888/platform.h"
#include "../../../core/include/isa8888/service_hw.h"
#include "../../../core/include/isa8888/setup.h"
#include "../../../core/include/isa8888/pci_path.h"
#include "../../../core/include/isa8888/it8888_cfg.h"
#include "../../../core/cards/isa8888_bridge.h"
#include "../../../core/cards/isa8888_dosfront.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define SLOW_US   20000u
#define TICK_HZ   1024u
#define LOW_ID    0xD888u
#define HEAP      (3500u * 1024u)
#define JOB_STACK 16384u

/* ---- the low-memory segment: gus_ldr.asm ---- */

typedef struct gus_status {
  u32 version;
  u8 stopped, irq, dma, qpi;
  u16 slow_port, pad;
  u32 slow_us, max_us, accesses;
  u32 pm_ports, rm_ports;       /* accesses caught, by where they came from */
  u32 bad_mem, bios_waits, max_tick_us;
  u32 popfs;                    /* POPFDs replaced */
  isa8888_dosfront_stats f;
  u32 uploads, upload_bytes, timeouts, background, joins, irqs, tc_late;
  char last[120];               /* the last warning */
} gus_status;

typedef char status_fits[sizeof(gus_status) <= 400u ? 1 : -1];

typedef struct low {
  char sig[4];
  u16 psp, env;
  u32 old2f;
  u16 keep, paras, my2f, pad;
  u32 qpi;
  gus_status st;                /* at most 400 bytes: a small stack is above it */
} low;

/* ---- gus_pm.asm ---- */

typedef struct trap_frame {
  u32 gs, fs, es, ds, edi, esi, ebp, esp0, ebx, edx, ecx, eax;
  u32 ret_eip, ret_cs, err, eip, cs, efl, esp, ss;
} trap_frame;

#pragma pack(push, 1)
typedef struct rm_regs {
  u32 edi, esi, ebp, zero, ebx, edx, ecx, eax;
  u16 flags, es, ds, fs, gs, ip, cs, sp, ss;
} rm_regs;
#pragma pack(pop)

typedef struct pm_regs { u32 eax, ebx, ecx, edx, esi, edi, cf; } pm_regs;

extern void trap_in(void), trap_out(void), cli(void), int_rtc(void), rm_port(void);
extern void call_vector(u32 off, u32 sel);
extern void hdpmi_call(pm_regs *r);
extern void co_switch(u32 *save, u32 to);
extern void leave_pm(u32 off, u32 sel, u32 rm_csip, u32 rm_sssp);
extern u16 selcode, seldata;
extern u32 hdpmi_entry[2];

/* ---- the CPU ---- */

extern u8 in8(u32 port);
#pragma aux in8 = "in al,dx" parm [edx] value [al];
extern u16 in16(u32 port);
#pragma aux in16 = "in ax,dx" parm [edx] value [ax];
extern u32 in32(u32 port);
#pragma aux in32 = "in eax,dx" parm [edx] value [eax];
extern void out8(u32 port, u8 v);
#pragma aux out8 = "out dx,al" parm [edx] [al];
extern void out16(u32 port, u16 v);
#pragma aux out16 = "out dx,ax" parm [edx] [ax];
extern void out32(u32 port, u32 v);
#pragma aux out32 = "out dx,eax" parm [edx] [eax];
extern u64 tsc(void);
#pragma aux tsc = ".586" "rdtsc" value [edx eax];
extern u32 sel_rights(u32 sel);
#pragma aux sel_rights = "xor eax,eax" "lar eax,edx" parm [edx] value [eax];
extern u32 cpu_features(void);
#pragma aux cpu_features = ".586" "mov eax,1" "cpuid" value [edx] modify [eax ebx ecx];

/* INT 31h with the usual registers; the carry flag as the result */
static u32 g_ax, g_bx, g_cx, g_dx, g_si, g_di, g_cf;
extern void dpmi_(void);
#pragma aux dpmi_ = \
  "push ebp" \
  "mov eax,g_ax" "mov ebx,g_bx" "mov ecx,g_cx" "mov edx,g_dx" "mov esi,g_si" "mov edi,g_di" \
  "int 31h" \
  "mov g_ax,eax" "mov g_bx,ebx" "mov g_cx,ecx" "mov g_dx,edx" "mov g_si,esi" "mov g_di,edi" \
  "sbb eax,eax" "mov g_cf,eax" \
  "pop ebp" \
  modify [eax ebx ecx edx esi edi];
/* a real-mode address that calls proc, with the caller's registers in r; CX:DX, 0 = none */
extern u32 dpmi_callback(u32 proc, u32 code, rm_regs *r);
#pragma aux dpmi_callback = \
  "push ds" \
  "mov ds,cx" \
  "mov eax,303h" \
  "int 31h" \
  "pop ds" \
  "jnc ok" \
  "xor ecx,ecx" \
  "xor edx,edx" \
  "ok: movzx eax,cx" \
  "shl eax,16" \
  "mov ax,dx" \
  parm [esi] [ecx] [edi] value [eax] modify [ecx edx];
extern void dos_write(const char *p, u32 n);
#pragma aux dos_write = "mov ah,40h" "mov ebx,1" "int 21h" parm [edx] [ecx] modify [eax ebx];
/* the host's entry point for a vendor name */
extern u32 vendor_entry(const char *name, u32 *entry);
#pragma aux vendor_entry = \
  "push es" "push ecx" \
  "xor edi,edi" \
  "mov eax,168Ah" \
  "int 2Fh" \
  "pop ecx" \
  "mov [ecx],edi" \
  "mov [ecx+4],es" \
  "pop es" \
  "movzx eax,al" \
  parm [esi] [ecx] value [eax] modify [ebx edx edi];

/* ---- state ---- */

static low *lo;
static u32 base;                      /* our linear address: a linear address L is the pointer L - base */
static u32 tsc_mult;
static isa8888_svc svc;
static isa8888_backend be;
static isa8888_dosfront *front;
static u32 old_rtc[2];
static u32 rm_cb;                     /* the QPI callback, real mode */
static u32 qpi_entry, qpi_old;
static u8 bus, dev, fn;
static u16 alias = 0x8000u;
static u8 *dma;
static u32 dma_phys;
static u8 dma_card = 1, irq_card = 5;
static int stopped;
static int in_tick;

#define LIN(a) ((void *)((u32)(a) - base))

/* ---- memory: nothing is ever given back ---- */

static u8 heap[HEAP];
static u32 heap_used;
void *malloc(size_t n)
{
  u8 *p = heap + heap_used;
  n = (n + 15u) & ~15u;
  if (n > HEAP - heap_used)
    return NULL;
  heap_used += n;
  return p;
}
void *calloc(size_t n, size_t k) { return malloc(n * k); } /* the loader gave us zeros */
void free(void *p) { (void)p; }

/* ---- text: the C library's own formatting needs its start-up code ---- */

int vsnprintf(char *out, size_t size, const char *f, va_list ap)
{
  size_t n = 0;
#define PUT(ch) do { if (n + 1u < size) out[n] = (ch); ++n; } while (0)
  for (; *f; ++f) {
    char d[24];
    const char *s = d;
    int left = 0, plus = 0, zero = 0, wide = 0, neg = 0, width = 0, prec = -1, len;
    unsigned radix = 10;
    u64 v = 0;
    if (*f != '%') {
      PUT(*f);
      continue;
    }
    for (++f; *f == '-' || *f == '+' || *f == '0' || *f == ' '; ++f)
      *f == '-' ? (left = 1) : *f == '+' ? (plus = 1) : *f == '0' ? (zero = 1) : 0;
    for (; *f >= '0' && *f <= '9'; ++f)
      width = width * 10 + (*f - '0');
    if (*f == '.')
      for (++f, prec = 0; *f >= '0' && *f <= '9'; ++f)
        prec = prec * 10 + (*f - '0');
    for (; *f == 'l'; ++f)
      ++wide;
    switch (*f) {
    case 'c': d[0] = (char)va_arg(ap, int); len = 1; zero = 0; break;
    case 's':
      s = va_arg(ap, const char *);
      if (!s)
        s = "?";
      for (len = 0; s[len] && len != prec; ++len) {
      }
      zero = 0;
      break;
    case 'd': case 'i': case 'u': case 'x': case 'X': {
      const char *digits = *f == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
      char *p = d + sizeof d;
      if (*f == 'x' || *f == 'X')
        radix = 16;
      if (*f == 'd' || *f == 'i') {
        int64_t i = wide > 1 ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
        neg = i < 0;
        v = neg ? 0u - (u64)i : (u64)i;
      } else {
        v = wide > 1 ? va_arg(ap, u64) : (u64)va_arg(ap, unsigned);
      }
      do {
        *--p = digits[(unsigned)(v % radix)];
        v /= radix;
      } while (v);
      len = (int)(d + sizeof d - p);
      s = p;
      break;
    }
    case 'f': (void)va_arg(ap, u64); d[0] = '?'; len = 1; break; /* no floating point here */
    default: d[0] = *f; len = 1; if (!*f) --f; break;
    }
    width -= len + (neg || plus);
    if (!left && !zero)
      for (; width > 0; --width)
        PUT(' ');
    if (neg || plus)
      PUT(neg ? '-' : '+');
    if (!left)
      for (; width > 0; --width)
        PUT('0');
    for (; len > 0; --len)
      PUT(*s++);
    for (; width > 0; --width)
      PUT(' ');
  }
#undef PUT
  if (size)
    out[n < size ? n : size - 1u] = 0;
  return (int)n;
}
int snprintf(char *out, size_t size, const char *f, ...)
{
  va_list ap;
  int n;
  va_start(ap, f);
  n = vsnprintf(out, size, f, ap);
  va_end(ap);
  return n;
}

static void say(const char *fmt, ...)
{
  static char b[400];
  char o[2];
  va_list ap;
  const char *p, *q;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  for (p = b; *p; p = q) {
    for (q = p; *q && *q != '\n'; ++q) {
    }
    if (q > p)
      dos_write(p, (u32)(q - p));
    if (*q) {
      o[0] = '\r'; o[1] = '\n';
      dos_write(o, 2);
      ++q;
    }
  }
}

/* ---- real mode from here ---- */

static int rm_call(u32 fnc, u32 intno, rm_regs *r)
{
  g_ax = fnc; g_bx = intno; g_cx = 0;
  g_di = (u32)r;
  dpmi_();                            /* ES = our data */
  return g_cf ? -1 : 0;
}
static int rm_int(u32 n, rm_regs *r) { return rm_call(0x300, n, r); }
static int rm_far(u32 csip, rm_regs *r)
{
  r->cs = (u16)(csip >> 16);
  r->ip = (u16)csip;
  return rm_call(0x301, 0, r);
}

/* ---- the clock ---- */

static u32 now32(void)
{
  u64 t = tsc();
  return (u32)(t >> 32) * tsc_mult + (u32)(((u64)(u32)t * tsc_mult) >> 32);
}

static u32 bios_ticks(void) { return *(volatile u32 *)LIN(0x46C); }
static void wait_tick(void)
{
  u32 t = bios_ticks();
  while (bios_ticks() == t) {
  }
}

/* 4 BIOS ticks are 219701 us.  Two measurements must agree within 1%. */
static int clock_start(void)
{
  u32 d[2], a, i, tries;
  if (!(cpu_features() & 0x10u))
    return 0;
  for (tries = 0; tries < 3u; ++tries) {
    wait_tick();
    for (i = 0; i < 2u; ++i) {
      a = (u32)tsc();
      wait_tick(); wait_tick(); wait_tick(); wait_tick();
      d[i] = (u32)tsc() - a;
    }
    a = d[0] > d[1] ? d[0] - d[1] : d[1] - d[0];
    if (a < d[0] / 100u && d[0] > 1000000u) {
      tsc_mult = (u32)(((u64)219701u << 32) / d[0]);
      return 1;
    }
  }
  return 0;
}

/* ---- the platform for core hw/service_hw.c ---- */

#ifdef GUS_SIM
#include "gus8888_sim.c"
#else
#define hw_in8 in8
#define hw_in16 in16
#define hw_out8 out8
#define hw_out16 out16
#define hw_out32 out32
static u32 cfg_rd32(u8 b, u8 d, u8 f, u8 off)
{
  u32 keep = in32(0xCF8), v;          /* the interrupted program may be between its two */
  out32(0xCF8, 0x80000000u | ((u32)b << 16) | ((u32)d << 11) | ((u32)f << 8) | (off & 0xFCu));
  v = in32(0xCFC);
  out32(0xCF8, keep);
  return v;
}
static void cfg_wr(u8 off, u8 w, u32 v)
{
  u32 keep = in32(0xCF8);
  out32(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) | ((u32)fn << 8) | (off & 0xFCu));
  if (w == 1)
    out8(0xCFCu + (off & 3u), (u8)v);
  else if (w == 2)
    out16(0xCFCu + (off & 2u), (u16)v);
  else
    out32(0xCFC, v);
  out32(0xCF8, keep);
}
#endif

static int took(u32 t0, u16 where)
{
  u32 us = now32() - t0;
  gus_status *s = &lo->st;
  s->accesses++;
  if (us > s->max_us)
    s->max_us = us;
  if (us >= SLOW_US && !stopped) {
    stopped = 1;
    s->stopped = 1;
    s->slow_us = us;
    s->slow_port = where;
  }
  return stopped ? -1 : 0;
}

static int p_r8(void *c, uint16_t port, uint8_t *v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  *v = hw_in8(port);
  return took(t, port);
}
static int p_w8(void *c, uint16_t port, uint8_t v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  hw_out8(port, v);
  return took(t, port);
}
static int p_r16(void *c, uint16_t port, uint16_t *v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  *v = hw_in16(port);
  return took(t, port);
}
static int p_w16(void *c, uint16_t port, uint16_t v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  hw_out16(port, v);
  return took(t, port);
}
static int p_w32(void *c, uint16_t port, uint32_t v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  hw_out32(port, v);
  return took(t, port);
}
static int p_cfr(void *c, uint8_t off, uint8_t w, uint32_t *v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  *v = cfg_rd32(bus, dev, fn, off) >> ((off & 3u) * 8u);
  if (w < 4)
    *v &= w == 2 ? 0xFFFFu : 0xFFu;
  return took(t, off);
}
static int p_cfw(void *c, uint8_t off, uint8_t w, uint32_t v)
{
  u32 t;
  (void)c;
  if (stopped)
    return -1;
  t = now32();
  cfg_wr(off, w, v);
  return took(t, off);
}
static uint32_t p_ticks(void *c) { (void)c; return now32(); }
static int p_dmaw(void *c, uint32_t off, const uint8_t *data, uint32_t n)
{
  (void)c;
  memcpy(dma + off, data, n);
  return 0;
}

/* ---- uploads in the background: the bridge's job on a stack of its own.
   Its waits come back here until they are over. ---- */

static u8 job_stack[JOB_STACK];
static u32 job_sp, host_sp;
static void (*job_fn)(void *);
static void *job_arg;
static int job_live, in_job;
static u32 job_t0, job_wait_us;

static void job_main(void)
{
  job_fn(job_arg);
  job_live = 0;
  co_switch(&job_sp, host_sp);        /* does not come back */
}
static void job_run(void)
{
  in_job = 1;
  co_switch(&host_sp, job_sp);
  in_job = 0;
}
static void p_sleep(void *c, uint32_t ms)
{
  u32 t = now32();
  (void)c;
  if (in_job) {
    job_t0 = t;
    job_wait_us = ms * 1000u;
    in_job = 0;
    co_switch(&job_sp, host_sp);
    in_job = 1;
    return;
  }
  while (now32() - t < ms * 1000u) {
  }
}
static int f_job_start(void *c, void (*f)(void *), void *arg)
{
  u32 *sp = (u32 *)(job_stack + JOB_STACK) - 10;
  (void)c;
  if (job_live)
    return -1;
  memset(sp, 0, 10u * sizeof *sp);
  sp[8] = (u32)job_main;              /* behind co_switch's eight registers */
  job_fn = f;
  job_arg = arg;
  job_sp = (u32)sp;
  job_live = 1;
  job_run();                          /* to its first wait */
  return 0;
}
static int f_job_done(void *c, int wait)
{
  (void)c;
  while (job_live) {
    if (now32() - job_t0 < job_wait_us) {
      if (!wait)
        return 0;
      continue;
    }
    job_run();
  }
  return 1;
}

/* ---- the PC around the card (isa8888_dosfront) ---- */

static u32 vec_of(unsigned irq) { return irq < 8u ? 8u + irq : 0x68u + irq; }

static int f_irq_open(void *c, unsigned irq)
{
  (void)c;                            /* a timer interrupt came in, so interrupts are on */
  if (irq < 8u)
    return !((in8(0x21) >> irq) & 1u);
  return !((in8(0xA1) >> (irq - 8u)) & 1u) && !(in8(0x21) & 4u);
}

static void f_irq_call(void *c, unsigned irq)
{
  (void)c;
  g_ax = 0x204;                       /* whose handler is it now? */
  g_bx = vec_of(irq);
  dpmi_();
  if (!g_cf)
    call_vector(g_dx, g_cx & 0xFFFFu);
}

/* Memory by the address a game gave the DMA chip. */
static void f_mem_read(void *c, uint32_t phys, uint8_t *dst, uint32_t n)
{
  static u32 map_at, map_lin;
  (void)c;
  if (phys + n <= 0x110000u) {
    memcpy(dst, LIN(phys), n);
    return;
  }
  if (!map_lin || phys < map_at || phys + n > map_at + 0x20000u) {
    g_ax = 0x800;
    g_bx = phys >> 16;
    g_cx = 0;
    g_si = 2;
    g_di = 0;                         /* 128 KB from the 64 KB line below it */
    dpmi_();
    if (g_cf) {
      lo->st.bad_mem++;
      memset(dst, 0, n);
      return;
    }
    map_at = phys & 0xFFFF0000u;
    map_lin = (g_bx << 16) | (g_cx & 0xFFFFu);
  }
  memcpy(dst, LIN(map_lin + (phys - map_at)), n);
}

static void f_log(void *c, int level, const char *msg)
{
  (void)c;
  if (level > ISA8888_LOG_WARN)
    return;
  strncpy(lo->st.last, msg, sizeof lo->st.last - 1);
}

/* The PC's own DMA ports are caught too: the host does the access. */
static u32 uncaught(u16 port, u32 out, u32 val)
{
  pm_regs r;
  memset(&r, 0, sizeof r);
  r.eax = 8;
  r.ebx = out;
  r.edx = port;
  r.ecx = val;
  hdpmi_call(&r);
  return r.eax;
}
static uint8_t f_port_in(void *c, uint16_t port) { (void)c; return (u8)uncaught(port, 0, 0); }
static void f_port_out(void *c, uint16_t port, uint8_t v) { (void)c; uncaught(port, 1, v); }

typedef u8 __far *farp;
#define far_at(sel, off) ((farp)(((unsigned short)(sel)) :> ((void __near *)(off))))

/* ---- PUSHFD, CLI ... POPFD ----

   HDPMI32i runs programs with I/O privilege level 0, or it could not catch
   ports.  CLI and STI then come to it, but the CPU ignores the interrupt flag
   in a POPFD, without a word: after the usual `pushfd; cli; ...; popfd`
   interrupts stay off for good (Doom's music code hangs at the exit).

   So HDPMI32i tells us of each CLI (API function 9).  If a PUSHFD is just
   before it, the code behind it is read up to the end of the function, and
   each POPFD in it becomes a CLI too, one that we know: it does what the
   POPFD should have done.  (An INT 3 would go to the game's DOS extender.) */

/* The length of the 32-bit instruction at p; 0 = not one a compiler writes.
   *to = where a jump goes, relative to the next instruction, else 0. */
static unsigned insn_len(farp p, long *to)
{
  farp s = p;
  unsigned imm = 4, modrm = 0, n = 0, op;
  *to = 0;
  while (*p == 0x66 || *p == 0x26 || *p == 0x2E || *p == 0x36 || *p == 0x3E || *p == 0x64 || *p == 0x65 ||
         *p == 0xF2 || *p == 0xF3 || *p == 0xF0) {
    if (*p == 0x66)
      imm = 2;
    ++p;
  }
  op = *p++;
  if (op == 0x0F) {
    op = *p++;
    if (op >= 0x80 && op <= 0x8F) {
      *to = *(long __far *)p;
      n = 4;
    } else if ((op >= 0x90 && op <= 0x9F) || op == 0xAF || op == 0xA3 || op == 0xA5 || op == 0xAB || op == 0xAD ||
               (op >= 0xB2 && op <= 0xB7) || op == 0xBC || op == 0xBD || op == 0xBE || op == 0xBF || op == 0xBB ||
               op == 0xB3 || op == 0x02 || op == 0x03 || op == 0x01 || op == 0x00 || op == 0xC0 || op == 0xC1) {
      modrm = 1;
    } else if (op == 0xA4 || op == 0xAC || op == 0xBA) {
      modrm = 1;
      n = 1;
    } else if (!((op >= 0xC8 && op <= 0xCF) || op == 0xA0 || op == 0xA1 || op == 0xA8 || op == 0xA9 || op == 0xA2 ||
                 op == 0x31)) {
      return 0;
    }
  } else if (op < 0x40) {
    switch (op & 7u) {
    case 4: n = 1; break;
    case 5: n = imm; break;
    case 6: case 7: break;
    default: modrm = 1;
    }
  } else if (op < 0x62) {
  } else if (op < 0x68) {
    if (op != 0x62 && op != 0x63)
      return 0;
    modrm = 1;
  } else if (op < 0x70) {
    n = op == 0x68 ? imm : op == 0x69 ? imm : op == 0x6A || op == 0x6B ? 1 : 0;
    modrm = op == 0x69 || op == 0x6B;
  } else if (op < 0x80) {
    *to = *(signed char __far *)p;
    n = 1;
  } else if (op < 0x90) {
    modrm = 1;
    n = op == 0x81 ? imm : op < 0x84 ? 1 : 0;
  } else if (op < 0xA0) {
    n = op == 0x9A ? imm + 2u : 0;
  } else if (op < 0xA4) {
    n = 4;
  } else if (op < 0xB0) {
    n = op == 0xA8 ? 1 : op == 0xA9 ? imm : 0;
  } else if (op < 0xC0) {
    n = op < 0xB8 ? 1 : imm;
  } else if (op >= 0xD8 && op <= 0xDF) {
    modrm = 1;
  } else {
    switch (op) {
    case 0xC0: case 0xC1: case 0xC6: modrm = 1; n = 1; break;
    case 0xC7: modrm = 1; n = imm; break;
    case 0xC2: case 0xCA: n = 2; break;
    case 0xC4: case 0xC5: case 0xD0: case 0xD1: case 0xD2: case 0xD3: case 0xFE: case 0xFF: modrm = 1; break;
    case 0xC8: n = 3; break;
    case 0xC3: case 0xC9: case 0xCB: case 0xCC: case 0xCF: case 0xD7: case 0xF4: case 0xF5: break;
    case 0xCD: case 0xE4: case 0xE5: case 0xE6: case 0xE7: n = 1; break;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xEB: *to = *(signed char __far *)p; n = 1; break;
    case 0xE8: n = 4; break;
    case 0xE9: *to = *(long __far *)p; n = 4; break;
    case 0xEC: case 0xED: case 0xEE: case 0xEF: break;
    case 0xF6: modrm = 1; n = (*p & 0x38u) < 0x10u ? 1 : 0; break;
    case 0xF7: modrm = 1; n = (*p & 0x38u) < 0x10u ? imm : 0; break;
    default:
      if (op < 0xF8 || op > 0xFD)
        return 0;
    }
  }
  if (modrm) {
    unsigned m = *p++, mod = m >> 6, rm = m & 7u;
    if (mod != 3u) {
      if (rm == 4u)
        rm = *p++ & 7u;
      if (mod == 0 && rm == 5u)
        p += 4;
      else
        p += mod == 1u ? 1 : mod == 2u ? 4 : 0;
    }
  }
  return (unsigned)(p - s) + n;
}

/* The POPFDs that are CLIs now, by linear address, with the code around each:
   another program may have a CLI of its own there later. */
#define POPS 1024u
static struct pop { u32 at, before, after; } pops[POPS];

static int pop_same(const struct pop *q)
{
  return q->at && q->before == *(u32 *)LIN(q->at - 4u) && q->after == *(u32 *)LIN(q->at + 1u);
}
static struct pop *pop_find(u32 at)
{
  u32 k = (at ^ (at >> 10)) & (POPS - 1u), n;
  for (n = 0; n < 16u; ++n, k = (k + 1u) & (POPS - 1u))
    if (pops[k].at == at && pop_same(&pops[k]))
      return &pops[k];
  return NULL;
}
static void pop_put(u32 at)
{
  u32 k = (at ^ (at >> 10)) & (POPS - 1u), n;
  for (n = 0; n < 16u; ++n, k = (k + 1u) & (POPS - 1u))
    if (pops[k].at == at || !pop_same(&pops[k])) {
      *(u8 *)LIN(at) = 0xFA;
      pops[k].at = at;
      pops[k].before = *(u32 *)LIN(at - 4u);
      pops[k].after = *(u32 *)LIN(at + 1u);
      lo->st.popfs++;
      return;
    }
}

static u32 sel_base(u32 sel)
{
  g_ax = 6;
  g_bx = sel;
  dpmi_();
  return (g_cx << 16) | (g_dx & 0xFFFFu);
}

/* The POPFDs from cs:eip to the end of the function. */
static void patch_popfds(u32 cs, u32 eip, u32 csbase)
{
  u32 at, far_to = eip, found[16], n_found = 0;
  for (at = eip; at - eip < 4096u;) {
    farp p = far_at(cs, at);
    long to;
    unsigned n = insn_len(p, &to), op = *p;
    if (n == 0)
      break;
    if (op == 0x9D && n_found < 16u)
      found[n_found++] = csbase + at;
    at += n;
    if (to > 0 && to < 4096 && at + (u32)to > far_to)
      far_to = at + (u32)to;
    if ((op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCF || op == 0xE9 || op == 0xEB) && at > far_to)
      break;
  }
  for (at = 0; at < n_found; ++at)      /* the bytes first: they may be next to each other */
    *(u8 *)LIN(found[at]) = 0xFA;
  for (at = 0; at < n_found; ++at)
    pop_put(found[at]);
}

typedef struct cli_frame {
  u32 gs, fs, es, ds, edi, esi, ebp, esp0, ebx, edx, ecx, eax, eip, cs, efl;
} cli_frame;

/* 1 = this CLI stands for a POPFD */
int pm_cli(cli_frame *f)
{
  farp p = far_at(f->cs, f->eip - 1u);  /* the CLI */
  u32 csbase;
  unsigned n;
  if (f->eip < 8u || !(sel_rights(f->cs) & 0x400000u))
    return 0;                           /* 16-bit code */
  csbase = sel_base(f->cs);
  if (pop_find(csbase + f->eip - 1u))
    return 1;
  for (n = 0; n < 5u && p[-1] != 0x9C; ++n, --p) /* registers saved or the flags fetched in between */
    if (!((p[-1] >= 0x50 && p[-1] <= 0x5F) || p[-1] == 0x1E || p[-1] == 0x06))
      return 0;
  if (p[-1] == 0x9C)
    patch_popfds(f->cs, f->eip, csbase);
  return 0;
}

/* ---- caught accesses ---- */

static u32 one_port(u16 port, unsigned w, int out, u32 v)
{
  if (out) {
    isa8888_dosfront_out(front, port, w, v);
    return v;
  }
  return isa8888_dosfront_in(front, port, w);
}

/* HDPMI: the error code says what the instruction was (HDPMIAPI.TXT) */
void pm_port(trap_frame *f, int out)
{
  u32 e = f->err;
  unsigned w = (e & 0x10u) ? ((e & 0x20u) ? 4u : 2u) : 1u, i;
  lo->st.pm_ports++;
  if (!(e & 8u)) {
    u16 port = (e & 0x40u) ? (u16)((e >> 8) & 0xFFu) : (u16)f->edx;
    u32 v = one_port(port, w, out, f->eax);
    if (!out)
      f->eax = w == 1u ? (f->eax & ~0xFFu) | (v & 0xFFu) : w == 2u ? (f->eax & ~0xFFFFu) | (v & 0xFFFFu) : v;
  } else {
    /* INS, OUTS, perhaps repeated */
    u32 mask = (e & 0x40u) ? 0xFFFFu : 0xFFFFFFFFu, n = (e & 0x80u) ? f->ecx & mask : 1u;
    u32 *ix = out ? &f->esi : &f->edi, seg = f->es, step = (f->efl & 0x400u) ? 0u - w : w;
    if (out)
      switch ((e >> 8) & 0xFFu) {
      case 0x26: seg = f->es; break;
      case 0x2E: seg = f->cs; break;
      case 0x36: seg = f->ss; break;
      case 0x64: seg = f->fs; break;
      case 0x65: seg = f->gs; break;
      default:   seg = f->ds; break;
      }
    for (; n; --n) {
      u32 v = 0;
      if (out) {
        for (i = 0; i < w; ++i)
          v |= (u32)*far_at(seg, (*ix & mask) + i) << (i * 8u);
        one_port((u16)f->edx, w, 1, v);
      } else {
        v = one_port((u16)f->edx, w, 0, 0);
        for (i = 0; i < w; ++i)
          *far_at(seg, (*ix & mask) + i) = (u8)(v >> (i * 8u));
      }
      *ix = (*ix & ~mask) | ((*ix + step) & mask);
      if (e & 0x80u)
        f->ecx = (f->ecx & ~mask) | ((f->ecx - 1u) & mask);
    }
  }
  f->eip += e & 7u;
}

/* QPI: AX = data, CX = what (bit 2 out, bit 3 word), DX = port */
void pm_rmport(rm_regs *r, u32 ret)
{
  u16 port = (u16)r->edx;
  if (isa8888_dosfront_owns(front, port)) {
    unsigned w = (r->ecx & 8u) ? 2u : 1u;
    u32 v = one_port(port, w, (r->ecx & 4u) != 0, r->eax & 0xFFFFu);
    lo->st.rm_ports++;
    if (!(r->ecx & 4u))
      r->eax = w == 1u ? (r->eax & ~0xFFu) | (v & 0xFFu) : (r->eax & ~0xFFFFu) | (v & 0xFFFFu);
    r->ip = (u16)ret;                 /* a far return for it */
    r->cs = (u16)(ret >> 16);
    r->sp += 4;
  } else if (qpi_old) {
    r->ip = (u16)qpi_old;             /* somebody else's port */
    r->cs = (u16)(qpi_old >> 16);
  } else {
    r->ip = (u16)ret;
    r->cs = (u16)(ret >> 16);
    r->sp += 4;
  }
}

/* ---- the clock chip's interrupt ---- */

static u8 cmos_rd(u8 r) { out8(0x70, r); return in8(0x71); }
static void cmos_wr(u8 r, u8 v) { out8(0x70, r); out8(0x71, v); }
static void rtc_on(void)
{
  cmos_wr(0x8A, (u8)((cmos_rd(0x8A) & 0xF0u) | 6u)); /* 1024 Hz, the usual setting */
  cmos_wr(0x8B, (u8)(cmos_rd(0x8B) | 0x40u));
  (void)cmos_rd(0x0C);
  out8(0xA1, (u8)(in8(0xA1) & ~1u));
  out8(0x21, (u8)(in8(0x21) & ~4u));
}

static void copy_stats(void)
{
  isa8888_stats s;
  gus_status *o = &lo->st;
  isa8888_get_stats(isa8888_dosfront_bridge(front), &s);
  isa8888_dosfront_get_stats(front, &o->f);
  o->uploads = s.ddma_arms;
  o->upload_bytes = (u32)s.dma_bytes;
  o->timeouts = s.ddma_timeouts;
  o->background = s.gus_async_uploads;
  o->joins = s.gus_async_joins;
  o->irqs = s.irqs_raised;
}

void pm_timer(void *frame)
{
  static u32 n;
  u32 t = now32();
  (void)frame;
  if (*(u8 *)LIN(0x4A0) & 1u) {
    /* the BIOS waits with this interrupt too (INT 15h 83h): its turn first,
       and it switches it off at the end */
    lo->st.bios_waits++;
    call_vector(old_rtc[0], old_rtc[1]);
    cmos_wr(0x8B, (u8)(cmos_rd(0x8B) | 0x40u));
    (void)cmos_rd(0x0C);
  } else {
    (void)cmos_rd(0x0C);
    out8(0xA0, 0x20);
    out8(0x20, 0x20);
  }
  isa8888_dosfront_tick(front);
  if ((++n & 63u) == 0 && !in_tick) {
    in_tick = 1;
    copy_stats();
    in_tick = 0;
  }
  t = now32() - t;
  if (t > lo->st.max_tick_us)
    lo->st.max_tick_us = t;
}

/* ---- the program part ---- */

static const char *env_get(const char *name)
{
  const char *e = (const char *)LIN((u32)lo->env << 4);
  size_t n = strlen(name);
  while (*e) {
    if (!memcmp(e, name, n) && e[n] == '=')
      return e + n + 1;
    e += strlen(e) + 1;
  }
  return NULL;
}

static gus_status *resident(void)
{
  rm_regs r;
  memset(&r, 0, sizeof r);
  r.eax = LOW_ID;
  if (rm_int(0x2F, &r) || (u16)r.eax != 0x3847u)
    return NULL;
  return &((low *)LIN((u32)r.es << 4))->st;
}

static int show(void)
{
  const gus_status *s = resident();
  if (!s) {
    say("gus8888 is not loaded.\n");
    return 1;
  }
  say("GUS on the ISA8888 for games: 240h, IRQ %u, DMA %u%s\n", s->irq, s->dma,
      s->qpi ? "" : " (no QPI: protected-mode games only)");
  say("caught accesses     %u from protected mode, %u from real mode, %u to the DMA chip\n", s->pm_ports, s->rm_ports,
      s->f.dma_accesses);
  say("uploads             %u (%u KB), %u in the background, %u waited for, %u with no end\n", s->uploads,
      s->upload_bytes / 1024u, s->background, s->joins, s->timeouts);
  say("interrupts          %u, not possible at once %u times\n", s->f.irqs, s->f.irq_waits);
  say("clock               %u ticks, %u while busy, the longest %u us, %u for the BIOS\n", s->f.ticks, s->f.busy_ticks,
      s->max_tick_us, s->bios_waits);
  say("POPFDs replaced     %u\n", s->popfs);
  say("card accesses       %u, the slowest %u us\n", s->accesses, s->max_us);
  if (s->f.reentered || s->bad_mem)
    say("PROBLEM             %u accesses inside another one, %u reads of memory that is not there\n", s->f.reentered,
        s->bad_mem);
  if (s->last[0])
    say("last warning        %s\n", s->last);
  if (s->stopped)
    say("STOPPED: an access at %Xh took %u us. Power off at the wall for 30 seconds.\n", s->slow_port, s->slow_us);
  return 0;
}

#ifndef GUS_SIM
static int path_rd(void *c, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v)
{
  (void)c;
  *v = cfg_rd32(b, d, f, off);
  return 1;
}

static int find_it8888(void)
{
  unsigned b, d, f;
  for (b = 0; b < 256u; ++b)
    for (d = 0; d < 32u; ++d)
      for (f = 0; f < 8u; ++f) {
        u32 v = cfg_rd32((u8)b, (u8)d, (u8)f, 0);
        if (v == 0x88881283u) {
          bus = (u8)b;
          dev = (u8)d;
          fn = (u8)f;
          return 1;
        }
        if (f == 0 && (v == 0xFFFFFFFFu || v == 0 || !(cfg_rd32((u8)b, (u8)d, 0, 0x0C) & 0x00800000u)))
          break;
      }
  return 0;
}

static int su_rd(void *c, uint8_t off, uint32_t *v) { (void)c; *v = cfg_rd32(bus, dev, fn, off); return 0; }

/* `it8dos setup` ran this boot, and the bridges pass the port block.  Reads only. */
static int is_set_up(void)
{
  isa8888_setup_ops op;
  isa8888_pci_node n[ISA8888_PATH_MAX];
  isa8888_bridge_plan pl;
  unsigned up = 0, i;
  int fifth;
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  if (isa8888_setup_state(&op, alias, &fifth) != ISA8888_SETUP_READY || (cfg_rd32(bus, dev, fn, 4) & 7u) != 7u)
    return 0;
  if (bus && !isa8888_path_walk(path_rd, NULL, 0, bus, n, ISA8888_PATH_MAX, &up))
    return 0;
  for (i = 0; i < up; ++i) {
#define CR(off) cfg_rd32(n[i].bus, n[i].dev, n[i].fn, off)
    isa8888_path_bridge_plan(&n[i], CR(0x04), CR(0x1C), CR(0x30), CR(0x3C), (u8)CR(0x40), alias, (u32)alias + 0xFFFu, &pl);
#undef CR
    if (pl.flags)
      return 0;
  }
  return 1;
}
#endif

/* 64 KB for the card's DMA, below 16 MB and inside one 64 KB page.  From XMS;
   128 KB are taken so that a whole page is in them. */
static int dma_alloc(void)
{
  rm_regs r;
  u32 entry, phys;
  memset(&r, 0, sizeof r);
  r.eax = 0x4300;
  if (rm_int(0x2F, &r) || (r.eax & 0xFFu) != 0x80u)
    return 0;
  memset(&r, 0, sizeof r);
  r.eax = 0x4310;
  if (rm_int(0x2F, &r))
    return 0;
  entry = ((u32)r.es << 16) | (r.ebx & 0xFFFFu);
  memset(&r, 0, sizeof r);
  r.eax = 0x0900;
  r.edx = 128;
  if (rm_far(entry, &r) || (u16)r.eax != 1u)
    return 0;
  r.eax = 0x0C00;                     /* lock: DX = its handle */
  if (rm_far(entry, &r) || (u16)r.eax != 1u)
    return 0;
  phys = (r.edx << 16) | (r.ebx & 0xFFFFu);
  phys = (phys + 0xFFFFu) & 0xFFFF0000u;
  if (phys + 0x10000u > 0x1000000u)
    return 0;
  g_ax = 0x800;
  g_bx = phys >> 16;
  g_cx = 0;
  g_si = 1;
  g_di = 0;
  dpmi_();
  if (g_cf)
    return 0;
  dma = (u8 *)LIN((g_bx << 16) | (g_cx & 0xFFFFu));
  dma_phys = phys;
  return 1;
}

static const struct { u16 first, n; } dma_ports[] = { { 0x00, 16 }, { 0x81, 3 }, { 0x87, 1 } };

static int catch_pm(u16 first, u16 n)
{
  static u32 procs[4];
  pm_regs r;
  procs[0] = (u32)trap_in;
  *(u16 *)&procs[1] = selcode;
  *(u32 *)((u8 *)procs + 6) = (u32)trap_out;
  *(u16 *)((u8 *)procs + 10) = selcode;
  memset(&r, 0, sizeof r);
  r.eax = 6;
  r.edx = first;
  r.ecx = n;
  r.esi = (u32)procs;
  hdpmi_call(&r);
  return r.cf ? 0 : 1;
}

static int qpi(u16 ax, u16 dx, rm_regs *r)
{
  r->eax = ax;
  r->edx = dx;
  return rm_far(qpi_entry, r) || (r->flags & 1u) ? 0 : 1;
}

/* Jemm's QPIEMU: real-mode programs */
static int catch_rm(const isa8888_config *cfg)
{
  rm_regs r;
  unsigned i, k;
  static rm_regs cb_regs;
  qpi_entry = lo->qpi;
  if (!qpi_entry)
    return 0;
  memset(&r, 0, sizeof r);
  if (!qpi(0x1A06, 0, &r))
    return 0;
  qpi_old = ((u32)r.es << 16) | (r.edi & 0xFFFFu);
  if (!(rm_cb = dpmi_callback((u32)rm_port, selcode, &cb_regs)))
    return 0;
  memset(&r, 0, sizeof r);
  r.es = (u16)(rm_cb >> 16);
  r.edi = rm_cb & 0xFFFFu;
  if (!qpi(0x1A07, 0, &r))
    return 0;
  for (i = 0; i < (unsigned)cfg->n_ranges; ++i)
    for (k = cfg->ranges[i].guest_first; k <= cfg->ranges[i].guest_last; ++k)
      qpi(0x1A09, (u16)k, &r);
  for (i = 0; i < sizeof dma_ports / sizeof dma_ports[0]; ++i)
    for (k = 0; k < dma_ports[i].n; ++k)
      qpi(0x1A09, (u16)(dma_ports[i].first + k), &r);
  return 1;
}

/* ULTRASND=240,playback DMA,record DMA,GF1 IRQ,MIDI IRQ */
static int settings(void)
{
  const char *u = env_get("ULTRASND");
  unsigned long v[4];
  int i;
  if (!u) {
    say("SET ULTRASND=240,1,1,5,5 is missing: games look for it. The card is taken as that.\n");
    return 1;
  }
  for (i = 0; i < 4; ++i) {
    char *end;
    v[i] = strtoul(u, &end, i ? 10 : 16);
    if (end == u || *end != ',')
      break;
    u = end + 1;
  }
  if (i < 4 || v[0] != 0x240ul || (v[1] != 1ul && v[1] != 3ul) || (v[3] != 5ul && v[3] != 7ul && v[3] != 3ul)) {
    say("ULTRASND must be 240,1,1,5,5 (DMA 1 or 3, IRQ 3, 5 or 7).\n");
    return 0;
  }
  dma_card = (u8)v[1];
  irq_card = (u8)v[3];
  return 1;
}

static int has_word(const char *cmd, unsigned n, const char *w)
{
  unsigned k = strlen(w), i;
  for (i = 0; i + k <= n; ++i)
    if (!memicmp(cmd + i, w, k))
      return 1;
  return 0;
}

/* Resident: back to real mode by the host's raw switch, then DOS keeps the
   low-memory part.  The host stays, and so does everything of ours in it. */
static void stay(u32 low_lin)
{
  u32 seg = low_lin >> 4, sp = 24u + 640u;
  g_ax = 0x200;
  g_bx = 0x2F;
  dpmi_();
  lo->old2f = (g_cx << 16) | (g_dx & 0xFFFFu);
  g_ax = 0x201;
  g_bx = 0x2F;
  g_cx = seg;
  g_dx = lo->my2f;
  dpmi_();
  g_ax = 0x306;                       /* SI:EDI = the switch to real mode */
  dpmi_();
  leave_pm(g_di, g_si & 0xFFFFu, (seg << 16) | lo->keep, (seg << 16) | sp);
}

int pm_main(u32 low_lin, u32 our_base, u32 selflat)
{
  static isa8888_platform pl;
  static isa8888_svc_opts so;
  static isa8888_config cfg;
  static isa8888_dosfront_env env;
  const u8 *tail;
  const char *a;
  unsigned i;
  u8 v = 0;
  rm_regs r;

  (void)selflat;
  base = our_base;
  lo = (low *)LIN(low_lin);
  tail = (const u8 *)LIN(((u32)lo->psp << 4) + 0x80u);
  if (has_word((const char *)tail + 1, tail[0], "/s"))
    return show();
  if (tail[0] > 1u) {
    say("gus8888: a GUS on the ISA8888 for games on real DOS\n"
        "  it8dos setup         first, once after the PC was switched on\n"
        "  hdpmi32i -r -x       the program it works through\n"
        "  gus8888              load it\n"
        "  gus8888 /s           what it did so far\n"
        "To take it out, restart the PC.\n");
    return has_word((const char *)tail + 1, tail[0], "/?") ? 0 : 1;
  }
  if (resident()) {
    say("gus8888 is loaded already.\n");
    return 0;
  }
  if (!settings())
    return 1;
  a = env_get("IT8ALIAS");
  if (a && *a)
    alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  if (vendor_entry("HDPMI", hdpmi_entry) != 0) {
    say("The DPMI host is not HDPMI32I. Load HDPMI32I -r -x and no other.\n");
    return 1;
  }
  memset(&r, 0, sizeof r);
  r.eax = 0xD800;                     /* fd8888 answers here */
  if (!rm_int(0x13, &r) && (u16)r.eax == 0x8888u) {
    say("fd8888 is loaded, and both would use the card at once. Take it out first: fd8888 /u\n");
    return 1;
  }
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\n");
    return 1;
  }
#ifndef GUS_SIM
  if (!find_it8888()) {
    say("No IT8888 on the PCI bus.\n");
    return 1;
  }
  if (!is_set_up()) {
    say("The card is not set up in this boot. Run it8dos setup first.\n");
    return 1;
  }
#endif
  if (!dma_alloc()) {
    say("No 128 KB of XMS memory below 16 MB for the card's DMA.\n");
    return 1;
  }

  pl.io_read8 = p_r8;
  pl.io_write8 = p_w8;
  pl.io_read16 = p_r16;
  pl.io_write16 = p_w16;
  pl.io_write32 = p_w32;
  pl.cfg_read = p_cfr;
  pl.cfg_write = p_cfw;
  pl.ticks_us = p_ticks;
  pl.sleep_ms = p_sleep;
  pl.dma_size = 0x10000u;
  pl.dma_phys = dma_phys;
  pl.dma_write = p_dmaw;
  so.channel_allow = (u8)(1u << dma_card);
  so.stop_on_slow = 1;
  if (isa8888_svc_open(&svc, &pl, &so) != ISA8888_SVC_OK) {
    say("The IT8888 does not answer.\n");
    return 1;
  }
  isa8888_svc_backend(&svc, &be);

  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.irq = irq_card;
  cfg.dma = dma_card;
  cfg.gus_upload_ddma = 1;            /* as DOSBox-X's defaults */
  cfg.gus_async = 1;
  cfg.gus_reg_gap_us = 50;
  isa8888_config_add_range(&cfg, 0x240, 0x24F, (u16)(alias + 0x240u));
  isa8888_config_add_range(&cfg, 0x340, 0x347, (u16)(alias + 0x340u));
  if (be.port_read(be.ctx, (u16)(alias + 0x246u), &v) || v == 0xFFu) {
    say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\n"
                : "No GUS answers at 240h. A PicoGUS must be in GUS mode.\n");
    return 1;
  }
  env.irq_open = f_irq_open;
  env.irq_call = f_irq_call;
  env.mem_read = f_mem_read;
  env.log = f_log;
  env.port_in = f_port_in;
  env.port_out = f_port_out;
  env.job_start = f_job_start;
  env.job_done = f_job_done;
  front = isa8888_dosfront_create(&cfg, &be, &env);
  if (!front) {
    say("The GUS code did not start (memory?).\n");
    return 1;
  }

  /* from here on it stays */
  for (i = 0; i < (unsigned)cfg.n_ranges; ++i)
    if (!catch_pm(cfg.ranges[i].guest_first, (u16)(cfg.ranges[i].guest_last - cfg.ranges[i].guest_first + 1u))) {
      say("This HDPMI cannot catch ports. The file must be HDPMI32I.EXE, with the I.\n");
      return 1;
    }
  for (i = 0; i < sizeof dma_ports / sizeof dma_ports[0]; ++i)
    catch_pm(dma_ports[i].first, dma_ports[i].n);
  {
    pm_regs q;
    memset(&q, 0, sizeof q);
    q.eax = 9;                        /* tell us of each CLI */
    q.ecx = selcode;
    q.edx = (u32)cli;
    hdpmi_call(&q);
  }
  lo->st.version = 1;
  lo->st.irq = irq_card;
  lo->st.dma = dma_card;
  lo->st.qpi = (u8)catch_rm(&cfg);
  g_ax = 0x204;
  g_bx = 0x70;
  dpmi_();
  old_rtc[0] = g_dx;
  old_rtc[1] = g_cx & 0xFFFFu;
  g_ax = 0x205;
  g_bx = 0x70;
  g_cx = selcode;
  g_dx = (u32)int_rtc;
  dpmi_();
  rtc_on();
  say("The GUS on the ISA8888 is at 240h for games now, IRQ %u, DMA %u.%s\n", irq_card, dma_card,
      lo->st.qpi ? "" : "\nReal-mode games will not find it: load JEMMEX and JLOAD QPIEMU.DLL first for those.");
  stay(low_lin);
  return 0;
}

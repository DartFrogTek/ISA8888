/* SPDX-License-Identifier: MIT */
/*
 * gus8888 - a sound card behind the ISA8888 (a Gravis UltraSound, a Sound
 * Blaster, or a PicoGUS in any mode but USB) for games on real DOS, a resident
 * program.
 *
 *   it8dos setup            once per boot
 *   gus8888                 load it (gusload.bat loads what it needs first)
 *   gus8888 /s              what it did so far
 *   gus8888 /k=30,44,15     in 30 seconds, type these keys (scan codes, hex)
 *                           into the game: a test ends it that way
 *   gus8888 /g=5,60,44,15   play: from 5 to 60 seconds run forward and fire,
 *                           then type these keys
 *   gus8888 /g=5,60,44,15+1C,1C   before that, type the keys behind the +
 *                           (through a menu); -02 at the end: this one too in
 *                           every round (a weapon that is safe near a wall)
 *   gus8888 /c=DOOM         one line, PASS or FAIL, on what it did since the
 *                           last /k or /c
 *   gus8888 /p              load it, and do not use the card's real interrupt
 *   gus8888 /joy            load it, with the PicoGUS's joystick port
 *   gus8888 /sb             load it for the Sound Blaster, with a GUS next to it
 *   gus8888 /set            the SET BLASTER line for a batch file; exit code 2 for
 *                           a Sound Blaster, 0 for a GUS, 3 for ports only
 *
 * A PicoGUS says which mode it is in (`it8dos mode` changes it), and the ports of
 * that mode are caught: GUS, AdLib, Tandy and CMS, and its MIDI port in all of them.
 * All but the GUS and the Sound Blaster are port accesses only, without DMA.
 *
 * A game talks to a GUS at 240h, to the PC's DMA chip, and waits for IRQ 5.
 * The card is at 8240h, its DMA goes through the IT8888, and its interrupt
 * comes on a PCI line, if the small interrupt board is on the ISA8888 at all.
 * This program sits between: it catches the port accesses and gives the game
 * the interrupt.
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
 * With the interrupt board the card is asked when its real interrupt comes, else
 * at each of these ticks.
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
#include "../../../core/cards/isa8888_pair.h"
#include "../../../core/cards/isa8888_find.h"
#include "../../../core/cards/isa8888_gf1.h"
#include "../../../core/cards/isa8888_pgus.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define SLOW_US   20000u
#define TICK_HZ   1024u
#define RTC_US    977u                /* 1 / TICK_HZ */
#define SB_LAG_US 3000u                /* the card plays this far behind the game's DMA chip, which looks at each tick */
#define PIO_MAX   256u                /* uploads up to this size without DMA */
#define SLICE_US  800u                /* a larger one that the CPU sends: this long at a tick, then as long a rest */
#define LOW_ID    0xD888u
#define HEAP      (3500u * 1024u)
#define JOB_STACK 16384u

/* ---- the low-memory segment: gus_ldr.asm ---- */

#include "gus_low.h"
typedef struct gus_status {
  u32 version;
  u8 stopped, irq, dma, qpi;
  u16 slow_port, pad;
  u32 slow_us, max_us, accesses;
  u32 pm_ports, rm_ports;       /* accesses caught, by where they came from */
  u32 bad_mem, bios_waits, max_tick_us;
  u32 popfs;                    /* POPFDs replaced */
  isa8888_dosfront_stats f;
  u32 uploads, upload_bytes, timeouts, background, joins, irqs;
  u32 key_wait;                 /* clock ticks to the next key */
  u8 key[12], n_keys, key_pos;  /* scan codes, 0 = no keys */
  u16 keys_sent;
  u32 m_uploads, m_irqs, m_timeouts, m_ticks, m_busy, m_now, m_bios; /* the counts at the last /k or /c */
  u32 busy_us;                  /* time spent in here, not in the game */
  u32 now_us;                   /* the clock at the last copy of the counts */
  u32 made_up;                  /* lost timer interrupts given to the game later */
  u32 pit_us, pit_sets;         /* the last timer period a game set */
  u32 pio;                      /* uploads by the CPU */
  u32 woken;                    /* times the clock's interrupt had stopped */
  u8 woke[8];                   /* what was found the first time: wake_clock() */
  u8 w_irq, w_pirq, w_was, w_given_up; /* the card's real interrupt: IRQ (0 = not used), PIRQ 1-8, its old IRQ */
  u32 play;                     /* clock ticks of playing left, once key_wait is over (/g) */
  u8 n_first, first_pos;        /* keys before playing: the last n_first of key[], behind the n_keys */
  u8 each, pad2;                /* a key for every round of playing, 0 = none */
  u16 freed;                    /* times the timer was in service for good: timer_free() */
  u32 w_came, w_nobody, w_missed, m_wire; /* it came; the card had nothing; the card asked and it did not come */
  u8 mode, has;                 /* the PicoGUS's mode, 0 = a GUS that is none; ISA8888_PGUS_* that are caught */
  u16 pad3;
  u32 m_ports;                  /* accesses at the last /k or /c */
  u8 sb, sb_minor;              /* a Sound Blaster is played: its DSP version */
  u16 sb_held;                  /* starts that waited for the floppy */
  u32 sb_starts, sb_card, sb_timed, sb_pauses, sb_away; /* sounds; their interrupts, by the card and by the clock; pauses for the floppy, the longest in ms */
  u32 m_starts;
  u8 irq2, dma2;                /* the GUS's next to that Sound Blaster, 0 = there is none */
  u8 dma16, pad4;               /* the Sound Blaster's 16-bit channel for games, 0 = the 8-bit one */
  char last[80];                /* the last warning */
  /* for gus16.exe, the way in for programs with a 16-bit DOS extender */
  u32 p16_call;                 /* the real-mode address to call for an access, as QPI does; 0 = none */
  u16 p16[P16_MAX][2];          /* the ports: first, how many */
  u8 p16_n, p16_on;             /* that program is loaded */
  u16 pad5;
  u32 p16_ports, p16_popfs;     /* its counts; the accesses are in rm_ports too */
  u32 dma_at;                         /* the memory for the card's DMA */
  u32 sb_ff;                          /* looks at the card's interrupt that gave FFh */
  u32 sb_w16, sb_ch5, sb_switch;      /* 16-bit sounds; over the card's DMA 5; changes of the channel */
} gus_status;

typedef char status_fits[sizeof(gus_status) <= 512u ? 1 : -1];

typedef struct low {
  char sig[4];
  u16 psp, env;
  u32 old2f;
  u16 keep, paras, my2f, p16_at;
  u32 qpi;
  gus_status st;                /* at most 512 bytes: a small stack is above it */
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

extern void trap_in(void), trap_out(void), cli(void), int_rtc(void), int_wire(void), rm_port(void);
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
static u8 dma_card = 1, irq_card = 5;     /* of the GUS, or of a Sound Blaster alone */
static u8 dma_sb, irq_sb;                 /* of a Sound Blaster next to a GUS */
static u8 is_gus = 1;                   /* its GUS is the one to play, not only ports */
static u8 is_sb;                        /* a Sound Blaster is.  Both: two cards in one game */
#define MIDI_IRQ 9u                   /* the IRQ 2 of an old PC */
static int stopped;
static int in_tick;
static int in_call;                   /* a handler of the game is running */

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
  static char b[1600];                /* the whole of the longest text, /? */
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

static uint64_t f_us(void *c)         /* the same without its end after 71 minutes */
{
  u64 t = tsc();
  (void)c;
  return (t >> 32) * tsc_mult + (((u64)(u32)t * tsc_mult) >> 32);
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

/* ---- the other drivers on this ISA8888 (it8share.h) ---- */

typedef volatile struct it8_share *it8sh_t;
#define IT8SH_FAR
static u32 it8sh_tsc(void) { return (u32)tsc(); }
#define IT8SH_TOUCH
#include "../it8dos/it8share.h"
#include "../it8dos/it8dma.h"

static int took(u32 t0, u16 where, u8 wr)
{
  u32 us = now32() - t0;
  gus_status *s = &lo->st;
  it8sh_touch((u8)(IT8SH_LAST_SND | wr));
  s->accesses++;
  if (us > s->max_us)
    s->max_us = us;
  if (us >= SLOW_US && !stopped) {
    stopped = 1;
    s->stopped = 1;
    s->slow_us = us;
    s->slow_port = where;
    sh->stopped = 1;
  }
  return stopped ? -1 : 0;
}

/* A Sound Blaster 16's mixer wants a moment between the register's number and
   its data (Linux's sb_mixer.c waits 10 us each time). */
#define MIX_US 10u
static u32 mix_at;                    /* the number was written then, | 1; 0 = long ago */
static void mix_wait(u16 port)
{
  if (!mix_at || port != (u16)(alias + 0x225u))
    return;
  while (now32() - mix_at < MIX_US) {
  }
  mix_at = 0;
}

/* Before each access.  Everything here runs with interrupts off. */
static int may(void)
{
  if (sh->stopped)
    stopped = 1;
  if (stopped)
    return 0;
  if (!((sh->turn & IT8SH_LONG) && (sh->last & IT8SH_LAST_SND)))
    it8sh_pace();                     /* our own DMA, and nobody else's access before */
  return 1;
}

static int p_r8(void *c, uint16_t port, uint8_t *v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  mix_wait(port);
  t = now32();
  *v = hw_in8(port);
  return took(t, port, 0);
}
static int p_w8(void *c, uint16_t port, uint8_t v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  mix_wait(port);
  t = now32();
  hw_out8(port, v);
  if (port == (u16)(alias + 0x224u))
    mix_at = (now32() - 1u) | 1u;
  return took(t, port, 1);
}
static int p_r16(void *c, uint16_t port, uint16_t *v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  t = now32();
  *v = hw_in16(port);
  return took(t, port, 0);
}
static int p_w16(void *c, uint16_t port, uint16_t v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  t = now32();
  hw_out16(port, v);
  return took(t, port, 1);
}
static int p_w32(void *c, uint16_t port, uint32_t v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  t = now32();
  hw_out32(port, v);
  return took(t, port, 1);
}
static int p_cfr(void *c, uint8_t off, uint8_t w, uint32_t *v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  t = now32();
  *v = cfg_rd32(bus, dev, fn, off) >> ((off & 3u) * 8u);
  if (w < 4)
    *v &= w == 2 ? 0xFFFFu : 0xFFu;
  return took(t, off, 0);
}
static int p_cfw(void *c, uint8_t off, uint8_t w, uint32_t v)
{
  u32 t;
  (void)c;
  if (!may())
    return -1;
  t = now32();
  cfg_wr(off, w, v);
  return took(t, off, 1);
}
static uint32_t p_ticks(void *c) { (void)c; return now32(); }
static int p_dmaw(void *c, uint32_t off, const uint8_t *data, uint32_t n)
{
  (void)c;
#ifdef GUS_QEMU
  if (sbe.ctx)
    s_advance((sim_ctx *)sbe.ctx);    /* what the card took so far was the old data */
#endif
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

/* ---- turns: one armed DMA channel at a time ----

   All of this runs in interrupts and caught accesses, perhaps inside
   fd8888's wait for a track.  So nothing here waits for the floppy. */

static int my_turn(void)              /* a DMA of ours is armed, for one upload or for as long as a Sound Blaster plays */
{
  u8 t = sh->turn & (u8)~IT8SH_LONG;
  return t != IT8SH_NONE && t != IT8SH_FDC;
}
static int (*svc_arm)(void *, unsigned, uint32_t, uint64_t);
static int (*svc_finish)(void *, int *);

static int t_ready(void *c)           /* arm_ready, as in core/cards/isa8888_share.c */
{
  int ready = sh->turn == IT8SH_NONE && (!sh->wants || sh->next);
  (void)c;
  if (!ready && sh->turn == IT8SH_FDC && !sh->next)
    sh->deferred++;
  if (ready || sh->turn == IT8SH_FDC)
    sh->next = 1;                     /* else the floppy waits for the last upload: it is next */
  sh->kept_tsc = it8sh_tsc();
  return ready;
}
static int t_stuck(void *c)
{
  (void)c;
  if (sh->turn == IT8SH_NONE)
    return 0;
  sh->by_cpu++;
  sh->next = 0;
  return 1;
}
static int t_arm(void *c, unsigned ch, uint32_t n, uint64_t deadline)
{
  uint8_t v;
  int rc;
  if (sh->turn != IT8SH_NONE)
    return -1;
  sh->next = 0;
  if (sh->guard && (sh->last & IT8SH_LAST_WR)) {
    sh->guard_reads++;
    if (p_r8(NULL, sh->guard, &v))
      return -1;
  }
  sh->turn = (u8)(1u + ch);
  rc = svc_arm(c, ch, n, deadline);
  if (rc)
    sh->turn = IT8SH_NONE;
  return rc;
}
static int sb_guard(void);
static int t_finish(void *c, int *gone)
{
  int rc;
  if (!my_turn()) {
    if (gone)
      *gone = 0;
    return 0;                         /* it would end the floppy's */
  }
  if ((sh->turn & IT8SH_LONG) && sb_guard())
    return -1;
  rc = svc_finish(c, gone);
  sh->turn = IT8SH_NONE;
  sh->kept_tsc = it8sh_tsc();
  return rc;
}

/* A Sound Blaster's DMA stays armed while the card plays.  When the floppy waits
   for its turn, the core pauses the card, and it plays on when the floppy has
   been quiet for a while: not in the short gaps between two tracks. */
#define QUIET_US 150000u
static int (*svc_ring)(void *, unsigned, uint32_t);
static u32 fdc_at;                    /* the floppy was last at it, | 1; 0 = never */

static void fdc_note(void)
{
  if (sh->turn == IT8SH_FDC || sh->wants)
    fdc_at = (now32() - 1u) | 1u;
}
/* The access before an arm or a finish is a read, whoever made the last one. */
static int sb_guard(void)
{
  uint8_t v;
  return (sh->last & IT8SH_LAST_WR) ? p_r8(NULL, (u16)(alias + 0x22Cu), &v) : 0;
}
static int t_wanted(void *c) { (void)c; return sh->wants; }
static int t_ring_ready(void *c)
{
  (void)c;
  fdc_note();
  return sh->turn == IT8SH_NONE && !(fdc_at && now32() - fdc_at < QUIET_US);
}
static int t_ring(void *c, unsigned ch, uint32_t n)
{
  int rc;
  if (sh->turn != IT8SH_NONE || sb_guard())
    return -1;
  sh->turn = (u8)(1u + ch);
  rc = svc_ring(c, ch, n);
  sh->turn = rc ? IT8SH_NONE : (u8)((1u + ch) | IT8SH_LONG);
  return rc;
}

/* `id8888 /boot` started the PC from a disk behind this ISA8888?  That disk works inside the
   BIOS's INT 13h and has not seen the block yet: from now on it takes turns too. */
static void share_disk(void)
{
  rm_regs r;
  u32 at = (u32)sh - (u32)LIN(0);
  memset(&r, 0, sizeof r);
  r.eax = 0x8813;
  r.ebx = 0x4449;
  r.ecx = at >> 4;
  r.esi = at & 15u;
  r.edx = 0x80;
  (void)rm_int(0x13, &r);
}

/* The block of an older driver, or a new one. */
static int share_open(void)
{
  rm_regs r;
  u32 m;
  memset(&r, 0, sizeof r);
  r.eax = 0x5200;                     /* DOS's list of its memory blocks */
  if (rm_int(0x21, &r))
    return 0;
  for (m = *(u16 *)LIN(((u32)r.es << 4) + (r.ebx & 0xFFFFu) - 2u); m && m < 0xFFFFu;) {
    const u8 *h = (const u8 *)LIN(m << 4);
    if (h[0] != 'M' && h[0] != 'Z')
      break;
    if (*(const u16 *)(h + 1) == IT8SH_OWNER && !memcmp(h + 8, IT8SH_NAME, 8) && !memcmp(h + 16, IT8SH_NAME, 8)) {
      sh = (it8sh_t)LIN((m + 1u) << 4);
      if (sh->version != IT8SH_VERSION)
        return 0;
      share_disk();
      return 1;
    }
    if (h[0] == 'Z')
      break;
    m += *(const u16 *)(h + 3) + 1u;
  }
  memset(&r, 0, sizeof r);
  r.eax = 0x4800;
  r.ebx = IT8SH_PARAS;
  if (rm_int(0x21, &r) || (r.flags & 1u))
    return 0;
  m = (r.eax & 0xFFFFu) << 4;
  *(u16 *)LIN(m - 15u) = IT8SH_OWNER;
  memcpy(LIN(m - 8u), IT8SH_NAME, 8);
  sh = (it8sh_t)LIN(m);
  it8sh_init(tsc_mult);
  share_disk();
  return 1;
}

/* ---- the PC around the card (isa8888_dosfront) ---- */

/* The time from an entry to its end, without the game's handlers inside. */
static u32 acct_t;
static void acct_in(void) { acct_t = now32(); }
static void acct_out(void) { lo->st.busy_us += now32() - acct_t; }

static u32 vec_of(unsigned irq) { return irq < 8u ? 8u + irq : 0x68u + irq; }

/* "interrupts inside each other", below */
#define HOLD_DEEP 1u                  /* two handlers deep */
#define HOLD_CALL 2u                  /* a handler is called from here */
static u8 held;                       /* why the timer waits, 0 = it does not */
static unsigned level;                /* handlers at work */
static void hold(u8 why);
static void release(u8 why);

/* The MIDI port's interrupt.  Only for a game that has taken it over: the BIOS
   takes an interrupt that nobody expects for a fault, and may shut off another
   one that is at work.  Games written for IRQ 2 open that and not IRQ 9, so its
   mask does not count. */
static u32 midi_vec[2];               /* the real-mode vectors 0Ah and 71h with no game */
static u32 midi_now(unsigned i) { return *(volatile u32 *)LIN(i ? 0x71u * 4u : 0x0Au * 4u); }
static int midi_open(void)
{
  return (midi_now(0) != midi_vec[0] || midi_now(1) != midi_vec[1]) && !(in8(0x21) & 4u);
}
/* The BIOS's handler for IRQ 9 calls that for IRQ 2, or should.  So a game that
   has only the old one is called without the BIOS. */
static void midi_call(void)
{
  rm_regs r;
  memset(&r, 0, sizeof r);
  (void)rm_int(midi_now(1) != midi_vec[1] ? 0x71u : 0x0Au, &r);
}

static int f_irq_open(void *c, unsigned irq)
{
  (void)c;                            /* a timer interrupt came in, so interrupts are on */
  if (irq == MIDI_IRQ)
    return midi_open();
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
  if (!g_cf) {
    /* The timer waits, or its handler could come inside this one: a tick in
       there does not see how deep it is, the stack is ours. */
    int inside = !in_call;
    u32 at = g_dx, sel = g_cx & 0xFFFFu;
    if (inside)
      hold(HOLD_CALL);
    in_call++;
    acct_out();                       /* the handler's time is the game's */
    if (irq == MIDI_IRQ)
      midi_call();                    /* the games that need it are real-mode ones */
    else
      call_vector(at, sel);
    acct_in();
    in_call--;
    if (inside)
      release(HOLD_CALL);
  }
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
#ifdef GUS_QEMU
  if (sbe.ctx) {
    for (; *msg; ++msg)
      out8(0x402, (u8)*msg);
    out8(0x402, 10);
    return;
  }
#endif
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
   POPFD should have done.  (An INT 3 would go to the game's DOS extender.)
   A 16-bit POPF, as in Apogee's sound code, becomes CLI and NOP. */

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
static struct pop { u32 at, before, after, word; } pops[POPS];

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
static void pop_put(u32 at, u32 word)
{
  u32 k = (at ^ (at >> 10)) & (POPS - 1u), n;
  for (n = 0; n < 16u; ++n, k = (k + 1u) & (POPS - 1u))
    if (pops[k].at == at || !pop_same(&pops[k])) {
      *(u8 *)LIN(at) = 0xFA;
      pops[k].at = at;
      pops[k].word = word;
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
  u32 at, far_to = eip, found[16], word[16], n_found = 0, n_near = 0, k;
  struct pop *near_by[32];
  for (at = eip; at - eip < 4096u;) {
    farp p = far_at(cs, at);
    long to;
    unsigned n = insn_len(p, &to), op = *p;
    if (n == 0)
      break;
    if (op == 0x66 && p[1] == 0x9D)
      op = 0x9D;
    if (op == 0x9D && n_found < 16u) {
      word[n_found] = *p == 0x66;
      found[n_found++] = csbase + at;
    }
    at += n;
    if (to > 0 && to < 4096 && at + (u32)to > far_to)
      far_to = at + (u32)to;
    if ((op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCF || op == 0xE9 || op == 0xEB) && at > far_to)
      break;
  }
  /* an older one a few bytes away gets a new neighbour */
  for (k = 0; k < POPS && n_found; ++k)
    for (at = 0; at < n_found && n_near < 32u; ++at)
      if (pops[k].at - found[at] + 8u <= 16u && pop_same(&pops[k])) {
        near_by[n_near++] = &pops[k];
        break;
      }
  for (at = 0; at < n_found; ++at) {    /* the bytes first: they may be next to each other */
    *(u8 *)LIN(found[at]) = 0xFA;
    if (word[at])
      *(u8 *)LIN(found[at] + 1u) = 0x90;
  }
  for (at = 0; at < n_found; ++at)
    pop_put(found[at], word[at]);
  for (k = 0; k < n_near; ++k) {
    near_by[k]->before = *(u32 *)LIN(near_by[k]->at - 4u);
    near_by[k]->after = *(u32 *)LIN(near_by[k]->at + 1u);
  }
}

typedef struct cli_frame {
  u32 gs, fs, es, ds, edi, esi, ebp, esp0, ebx, edx, ecx, eax, eip, cs, efl;
} cli_frame;

/* 1 = this CLI stands for a POPFD, 2 = for a 16-bit POPF */
int pm_cli(cli_frame *f)
{
  farp p = far_at(f->cs, f->eip - 1u);  /* the CLI */
  const struct pop *q;
  u32 csbase;
  unsigned n;
  if (f->eip < 8u || !(sel_rights(f->cs) & 0x400000u))
    return 0;                           /* 16-bit code */
  csbase = sel_base(f->cs);
  q = pop_find(csbase + f->eip - 1u);
  if (q)
    return q->word ? 2 : 1;
  for (n = 0; n < 5u && p[-1] != 0x9C; ++n, --p) /* registers saved or the flags fetched in between */
    if (!((p[-1] >= 0x50 && p[-1] <= 0x5F) || p[-1] == 0x1E || p[-1] == 0x06))
      return 0;
  if (p[-1] == 0x9C)
    patch_popfds(f->cs, f->eip, csbase);
  return 0;
}

/* ---- keys for a test (/k) ----

   The game's own keyboard handler is called as for IRQ 1, and gets the code
   when it reads port 60h.  Nothing is sent while DOS has the keyboard. */

static u32 key_vec0[4];               /* protected-mode vectors 9 and 8 with no game */
static int key_there;
static u8 key_code;

/* /g: these keys, over and over.  Forward and run stay down, the others are
   let go now and then: a pistol wants that, turning gets it off a wall, and
   Space opens doors and starts again after a death. */
static const struct { u16 ms; u8 code; } moves[] = {
  {0, 0x48}, {50, 0x36}, {100, 0x1D}, {500, 0xFE}, {700, 0xFD}, {1300, 0x9D}, {1400, 0x39}, {1500, 0xB9}, {1600, 0x1D},
  {2000, 0xFE}, {2200, 0xFD}, {2600, 0x4D}, {3000, 0xCD}, {3100, 0x9D}, {3200, 0xFF}
};
static const u8 let_go[] = {0x9D, 0xB9, 0xCD, 0xB6, 0xC8};

static void type_code(u8 code)
{
  key_code = code;
  key_there = 1;
  f_irq_call(NULL, 1);
  key_there = 0;
  lo->st.keys_sent++;
}

/* n ticks later; one key at most.  At the end all keys go up. */
static void play_tick(gus_status *s, u32 n)
{
  static u32 at;                      /* us into the round */
  static u8 pos, up;
  if (s->first_pos < s->n_first * 2u) {
    u8 code = s->key[s->n_keys + (s->first_pos >> 1)];
    type_code((s->first_pos & 1u) ? (u8)(code | 0x80u) : code);
    s->key_wait = (s->first_pos++ & 1u) ? TICK_HZ * 2u : TICK_HZ / 2u;
    at = pos = up = 0;
    return;
  }
  if (s->play > 1u) {
    if (!s->keys_sent)
      at = pos = up = 0;
    s->play = s->play > n + 1u ? s->play - n : 1u;
    at += n * RTC_US;
    if (at >= moves[pos].ms * 1000u) {
      if (moves[pos].code == 0xFF)
        at = pos = 0;
      else {
        u8 code = moves[pos++].code;
        if (code < 0xFDu)
          type_code(code);
        else if (s->each)
          type_code(code == 0xFEu ? s->each : (u8)(s->each | 0x80u));
      }
    }
    return;
  }
  type_code(let_go[up]);
  if (++up == sizeof let_go) {
    s->play = 0;
    s->key_wait = TICK_HZ;
  }
}

static void keys_tick(void)
{
  gus_status *s = &lo->st;
  static u32 last;
  u32 now = now32(), n = (now - last) / RTC_US; /* ticks get lost, the time does not */
  u8 code;
  last += n * RTC_US;
  if (!s->n_keys || in_call)
    return;
  if (s->key_wait) {
    s->key_wait -= n < s->key_wait ? n : s->key_wait;
    return;
  }
  g_ax = 0x204;
  g_bx = 9;
  dpmi_();
  if (g_cf || (g_dx == key_vec0[0] && (g_cx & 0xFFFFu) == key_vec0[1]) || !f_irq_open(NULL, 1))
    return;
  if (s->play) {
    play_tick(s, n);
    return;
  }
  code = s->key[s->key_pos >> 1];
  type_code((s->key_pos & 1u) ? (u8)(code | 0x80u) : code); /* pressed, then let go */
  s->key_wait = (s->key_pos & 1u) ? TICK_HZ * 3u / 4u : TICK_HZ * 3u / 10u;
  if (++s->key_pos >= s->n_keys * 2u) {
    s->key_pos = 0;
    s->key_wait = TICK_HZ * 5u;       /* still there?  Once more */
  }
}

/* ---- timer interrupts that got lost ----

   Nothing else runs while a game's sound handler does its work behind caught
   ports, and that can take 10 ms and more.  The interrupt controller remembers
   one timer interrupt of that time; the others are gone, and a game that
   counts them (its speed, its music) runs slow: Duke Nukem 3D at 60 to 75%.
   So: a clock chip tick (IRQ 8) that takes long, or comes late, says for how
   long interrupts were off, the timer's counter says how many requests there
   were in that time, and the game's timer handler is called for them
   afterwards. */

#define DEBT_MAX  250000u             /* us of lost time to make up: not a whole load screen */
static u32 pit_us;                    /* the timer's period, 0 = the BIOS's or too short to follow */
static u32 pit_new;
static u32 pit_n;                     /* the same in counts */
static u8 pit_lohi, pit_half;
static u8 pit_rd;                     /* the game has read half of the counter, */
static u32 pit_rd_at;                 /* at this time */
static u32 lost;                      /* interrupts still to be made up */
static u32 tick_at, tick_len;         /* the last clock chip tick: when, how long */
static u32 tick_n;                    /* ticks so far */

static void pit_out(u16 port, u8 v)
{
  u32 n;
  if (port == 0x43u) {
    if ((v >> 6) == 0)
      pit_rd = 0;
    if ((v >> 6) == 0 && (v & 0x30u)) { /* counter 0, not a latch command */
      pit_lohi = (u8)((v >> 4) & 3u);
      pit_half = 0;
    }
    return;
  }
  if (port != 0x40u)
    return;
  if (pit_lohi == 3u && !pit_half) {
    pit_new = v;
    pit_half = 1;
    return;
  }
  n = pit_lohi == 1u ? v : pit_lohi == 2u ? (u32)v << 8 : pit_new | ((u32)v << 8);
  pit_half = 0;
  if (!n)
    n = 65536u;
  pit_n = n;
  n = (u32)(((u64)n * 54925u) >> 16); /* 65536 counts are 54925 us */
  pit_us = n >= RTC_US && n < 54000u ? n : 0;
  lost = 0;
  if (pit_us)
    lo->st.pit_us = pit_us;
  lo->st.pit_sets++;
}

/* us since the timer's last interrupt request, from its counter */
static u32 pit_since(void)
{
  u32 st, c;
  out8(0x43, 0xC2);                   /* latch status and count of counter 0 */
  st = in8(0x40);
  c = in8(0x40);
  c |= (u32)in8(0x40) << 8;
  if (pit_rd)                         /* one half was read before: the high one came first */
    c = (c >> 8) | ((c & 0xFFu) << 8);
  if (!c)
    c = 65536u;
  c = c < pit_n ? pit_n - c : 0;
  if ((st & 6u) == 6u) {              /* square wave: twice through, by twos */
    c >>= 1;
    if (!(st & 0x80u))
      c += pit_n >> 1;
  }
  return (u32)(((u64)c * 54925u) >> 16);
}

/* Interrupts, or the timer's, were off from then on, and still are (now) or
   were until just before.  One request waits in the interrupt controller, but
   not for ever: it goes away with the timer's output, half a period later. */
static void lost_since(u32 from, int now)
{
  static u32 counted;                 /* up to this time */
  u32 w, since;
  if (!pit_us || held || pit_half || (pit_rd && now32() - pit_rd_at < 200u))
    return;                           /* held: at its end, all of it */
  if ((int32_t)(counted - from) > 0)
    from = counted;
  w = now32() - from;
  if (w > 1000000u || w <= (now ? pit_us / 2u : pit_us))
    return;
  since = pit_since();
  counted = from + w;
  if (w <= since)
    return;                           /* none in that time */
  lost += (w - since) / pit_us;       /* the requests in that time but one */
  if (now) {
    out8(0x20, 0x0A);
    if (!(in8(0x20) & 1u))
      lost++;
  }
  if (lost > DEBT_MAX / pit_us)
    lost = DEBT_MAX / pit_us;
}

/* At a clock chip tick, before anything else: how late is it?  After a long
   tick the timer interrupt that waited came first, so the time in that tick
   and the time since are counted apart. */
static void lost_note(u32 now)
{
  u32 end = tick_at + (tick_len > RTC_US ? tick_len : RTC_US);
  tick_at = now;
  tick_len = 0;                       /* not over yet */
  if ((int32_t)(now - end) > 0)
    lost_since(end, 0);
}

/* ---- interrupts inside each other ----

   Doom's sound library (DMX) lets interrupts in while it handles one and bears
   three inside each other.  At the fourth it stops telling the interrupt
   controller, and that is the last interrupt of all.  Its handlers take longer
   here than with a real GUS, so that did happen now and then.  A tick sees how
   deep it is from the stack it comes in on: every handler further in starts
   lower on the DOS extender's (DOS/4GW: 2C8h or 110h).  From two on, the timer
   waits; also while a handler is called from here inside another one. */

#define LEVELS    6u
#define LEVEL_MIN 0x100u              /* less than this lower is the same level */
#define HOLD_MAX  250000u             /* us */
static u32 lev[LEVELS], lev_ss;       /* the stack at each level, lev[0] = no handler at work */
static u32 base_at;                   /* the last time at level 0 */
static u32 held_at;

/* (frame): 15 dwords, then where the stack was.  0 = not known: on another
   stack, such as in the middle of a DOS or BIOS call, perhaps a handler's. */
static int level_now(const u32 *frame, u32 now)
{
  u32 sp = frame[15], ss = frame[16] & 0xFFFFu;
  if (now - base_at > 1000000u || (ss == lev_ss && sp > lev[0])) {
    lev_ss = ss;
    lev[0] = sp;
    level = 0;
  }
  if (ss != lev_ss)
    return 0;
  while (level && sp >= lev[level])
    level--;
  if (lev[level] - sp >= LEVEL_MIN && level + 1u < LEVELS)
    lev[++level] = sp;
  if (!level)
    base_at = now;
  return 1;
}

static void lost_since(u32 from, int now);

static void hold(u8 why)
{
  if (held)
    held |= why;
  else if (pit_us && !(in8(0x21) & 1u)) {
    held = why;
    held_at = now32();
    out8(0x21, (u8)(in8(0x21) | 1u));
  }
}

static void release(u8 why)
{
  if (!(held & why))
    return;
  held &= (u8)~why;
  if (!held) {
    out8(0x21, (u8)(in8(0x21) & ~1u));
    lost_since(held_at, 1);
  }
}

/* At its end, and never inside another handler. */
static void lost_repay(void)
{
  unsigned n;
  if (in_call || !pit_us || !lost)
    return;
  g_ax = 0x204;
  g_bx = 8;
  dpmi_();
  if (g_cf || (g_dx == key_vec0[2] && (g_cx & 0xFFFFu) == key_vec0[3])) {
    lost = 0;                         /* no game has the timer */
    return;
  }
  for (n = 0; n < 2u && pit_us && lost && f_irq_open(NULL, 0); ++n) {
    --lost;
    lo->st.made_up++;
    hold(HOLD_CALL);                  /* the real one waits meanwhile */
    f_irq_call(NULL, 0);
    release(HOLD_CALL);
  }
}

/* ---- the clock chip's interrupt ---- */

static u8 cmos_rd(u8 r) { out8(0x70, r); return in8(0x71); }
static void cmos_wr(u8 r, u8 v) { out8(0x70, r); out8(0x71, v); }

/* Its next interrupt comes only after this.  Twice: the BIOS's own code
   (system management mode) can come between the two halves of a read. */
static void clock_ack(void)
{
  (void)cmos_rd(0x0C);
  (void)cmos_rd(0x0C);
}

static void timer_last(void);
static void rtc_on(void)
{
  cmos_wr(0x8A, (u8)((cmos_rd(0x8A) & 0xF0u) | 6u)); /* 1024 Hz, the usual setting */
  cmos_wr(0x8B, (u8)(cmos_rd(0x8B) | 0x40u));
  clock_ack();
  out8(0xA1, (u8)(in8(0xA1) & ~1u));
  out8(0x21, (u8)(in8(0x21) & ~4u));
  timer_last();
}

/* Seen on the M93p once (2026-12-25), 31 seconds into a game: no more ticks,
   while the timer and the keyboard went on.  Without them no sound of the game
   ends.  So every caught access looks: if none came for long and none waits
   either, write down what the chips say and start them again. */
#define WAKE_US   50000u
static unsigned in_clock;             /* a tick is at work */

static u8 pic_rd(u32 port, u8 what)
{
  u8 v;
  out8(port, what);
  v = in8(port);
  out8(port, 0x0A);
  return v;
}

/* DMX again: the handler at its limit (the fourth inside each other) neither
   tells the controller at the start nor at the end, so the timer stays in
   service for good, and with the usual priorities that shuts out every other
   interrupt.  The holding above makes that rare, not impossible: on another
   stack the depth is not known.  So the timer and the keyboard come last here:
   the clock chip and the card still get in, and a tick ends what no handler is
   going to end. */
static void timer_last(void) { out8(0x20, 0xC1); }

static void timer_free(int at_base, u32 now)
{
  static u32 since, seen;
  static int in;
  if (!(pic_rd(0x20, 0x0B) & 1u)) {
    in = 0;
    return;
  }
  if (!in || now - seen > 20000u) {
    in = 1;
    since = now;
  }
  seen = now;
  if (now - since < (at_base ? 3000u : 50000u))
    return;
  out8(0x20, 0x60);
  in = 0;
  lo->st.freed++;
}

static void wake_clock(void)
{
  static u32 last;
  gus_status *s = &lo->st;
  u32 now = now32(), dt = now - tick_at;
  u8 w[8];
  unsigned i;
  if (dt < WAKE_US || (in_clock && dt < 2000000u) || now - last < 10000u)
    return;
  last = now;
  w[0] = pic_rd(0x20, 0x0B);          /* in service, the first controller */
  w[1] = pic_rd(0xA0, 0x0B);          /* the second */
  w[2] = pic_rd(0xA0, 0x0A);          /* asked for */
  w[3] = in8(0x21);                   /* masks */
  w[4] = in8(0xA1);
  if ((w[2] & 1u) && !(w[0] & 4u) && !(w[1] & 1u) && !(w[3] & 4u) && !(w[4] & 1u))
    return;                           /* it waits for the game to let interrupts in */
  if ((w[1] & 0xFEu) && dt < 500000u)
    return;                           /* another handler of the second one */
  w[5] = cmos_rd(0x8B);
  w[6] = cmos_rd(0x0C);
  w[7] = (u8)in_clock;
  if (w[1] & 1u)
    out8(0xA0, 0x60);                 /* never told that IRQ 8 is over */
  if (w[0] & 4u)
    out8(0x20, 0x62);
  rtc_on();
  if (!s->woken++)
    for (i = 0; i < 8u; ++i)
      s->woke[i] = w[i];
  tick_at = now;
  tick_len = 0;
}

/* ---- the card's real interrupt ----

   The small board on the ISA8888 pulls the slot's INTA# when the card raises
   its IRQ.  The PC's chipset takes that line to an IRQ of the PC, and on the
   M93p that is IRQ 5, the one games use for the card themselves.  So it is
   moved to another one, and the game's handler is still called from here only.

   The line is level triggered: it stays active until the game's handler has
   served the card.  So it is switched off at the interrupt controller when it
   comes, and on again when the card is quiet.  Meanwhile, and for all that is
   not an interrupt of the card (the end of an upload), the ticks go on. */

#define WIRE_AGAIN_US 5000u           /* on for less than this: the same one again */
#define WIRE_HOLD_US  1000u           /* it came and the card has nothing: off for this, */
#define WIRE_HOLD_MAX 64000u          /* up to this if that goes on */
#define WIRE_CHECK_US 50000u          /* the line is on: does the card ask in vain? */
#define WIRE_MISSES   3u
static struct {
  int on, off;                        /* in use; switched off at the controller now */
  int found, fresh;                   /* the card asked since it came; nobody looked yet */
  u8 irq, bit;
  u16 port;                           /* its controller's mask register */
  u32 on_at, until, hold, check_at;
  unsigned miss;
} wire;

static void wire_mask(int off)
{
  u8 m = in8(wire.port);
  out8(wire.port, off ? (u8)(m | wire.bit) : (u8)(m & ~wire.bit));
  wire.off = off;
  if (!off) {
    if (wire.irq >= 8u && (in8(0x21) & 4u))
      out8(0x21, (u8)(in8(0x21) & ~4u));
    wire.on_at = now32();
  }
}

/* The network card's packet driver (ne8888), if there is one: it is a real-mode
   program and has neither the interrupt line nor a clock that a game leaves
   alone, so it is called from here.  Its time is not the game's, but its
   receivers are called with interrupts off too.  1 = it was called. */
static int net_look(void)
{
  static int inside;
  rm_regs r;
  uint8_t v;
  u32 to = sh->net_entry;
  if (!to || inside || in_call || stopped || (my_turn() && !(sh->turn & IT8SH_LONG)) || (sh->net_wait == 2u && sh->turn == IT8SH_FDC))
    return 0;
  if (!sh->net_wait && (p_r8(NULL, sh->net_port, &v) || v == 0xFFu || !(v & sh->net_bits)))
    return 0;
  inside = 1;
  sh->net_calls++;
  memset(&r, 0, sizeof r);
  hold(HOLD_CALL);
  in_call++;
  (void)rm_far(to, &r);
  in_call--;
  release(HOLD_CALL);
  inside = 0;
  return 1;
}

/* The line is off: serve the card, and on again if that is over. */
static void wire_serve(void)
{
  int asked = 0, more = isa8888_dosfront_wire(front, &asked);
  u32 now;
  if (asked)
    wire.found = 1;
  if (more || !wire.on)
    return;
  now = now32();
  if (!wire.found) {
    if (wire.fresh) {
      wire.fresh = 0;
      lo->st.w_nobody++;
      wire.hold = !wire.hold ? WIRE_HOLD_US : wire.hold < WIRE_HOLD_MAX ? wire.hold * 2u : WIRE_HOLD_MAX;
      wire.until = now + wire.hold;
    }
    if ((int32_t)(wire.until - now) > 0)
      return;
  }
  wire_mask(0);
}

/* At each tick. */
static void wire_tick(void)
{
  gus_status *s = &lo->st;
  unsigned i;
  u32 now = now32();
  if (!wire.on)
    return;
  if (wire.off) {
    wire_serve();
    return;
  }
  if ((in8(wire.port) & wire.bit) || (wire.irq >= 8u && (in8(0x21) & 4u)))
    wire_mask(0);                     /* a game put an old mask back */
  if (now - wire.check_at < WIRE_CHECK_US)
    return;
  wire.check_at = now;
  if (isa8888_dosfront_look(front) != 1) {
    return;                           /* the usual case */
  }
  /* It asks.  Then the interrupt waits at the controller by now. */
  for (i = 0; i < 100u; ++i)
    if (pic_rd(wire.irq < 8u ? 0x20u : 0xA0u, 0x0A) & wire.bit) {
      wire.miss = 0;
      return;
    }
  s->w_missed++;
  if (++wire.miss < WIRE_MISSES)
    return;
  wire.on = 0;                        /* from now on each tick asks the card */
  wire_mask(1);
  s->w_given_up = 1;
  isa8888_set_irq_line(isa8888_dosfront_bridge(front), 0);
}

/* How deep in the game's handlers is this?  1 = in none. */
static int depth(const u32 *frame, u32 t)
{
  int at_base = level_now(frame, t) && level == 0;
  if (level >= 2u && t - base_at < HOLD_MAX)
    hold(HOLD_DEEP);
  else
    release(HOLD_DEEP);
  if (held && t - held_at > HOLD_MAX)
    release(held);                    /* a handler may be waiting for it */
  return at_base;
}

void pm_wire(void *frame)
{
  u32 t = now32();
  int again = wire.off;               /* a game switched it on, not we */
  acct_in();
  wire_mask(1);
  if (wire.irq >= 8u) {
    out8(0xA0, (u8)(0x60u | (wire.irq & 7u)));
    out8(0x20, 0x62);
  } else {
    out8(0x20, (u8)(0x60u | wire.irq));
  }
  if (wire.on) {
    lo->st.w_came++;
    if (!again) {
      wire.found = 0;
      wire.fresh = 1;
      if (t - wire.on_at >= WIRE_AGAIN_US)
        wire.hold = 0;
    }
    (void)depth((const u32 *)frame, t);
    wake_clock();
    if (net_look())
      wire.found = 1;                 /* its card pulls the same line */
    wire_serve();
  }
  acct_out();
}

/* ---- finding it, at load (from irqtest.c) ---- */

static u32 pc_cfg(u8 d, u8 off) { return 0x80000000u | ((u32)d << 11) | (off & 0xFCu); }
static u32 pc_rd32(u8 d, u8 off)
{
  u32 keep = in32(0xCF8), v;
  out32(0xCF8, pc_cfg(d, off));
  v = in32(0xCFC);
  out32(0xCF8, keep);
  return v;
}
static u8 pc_rd8(u8 d, u8 off) { return (u8)(pc_rd32(d, off) >> ((off & 3u) * 8u)); }
static void pc_wr8(u8 d, u8 off, u8 v)
{
  u32 keep = in32(0xCF8);
  out32(0xCF8, pc_cfg(d, off));
  out8(0xCFCu + (off & 3u), v);
  out32(0xCF8, keep);
}

static void wait_us(u32 us)
{
  u32 t = now32();
  while (now32() - t < us) {
  }
}

static u8 lpc, lpc_n;                 /* Intel's ISA bridge, and how many PIRQ lines it has */
static u8 rt[8], elcr1;               /* its routing as it was */
static u8 lpc_reg(unsigned i) { return (u8)(i < 4u ? 0x60u + i : 0x64u + i); }

static void lpc_find(void)
{
  u8 d;
  lpc_n = 0;
  for (d = 0; d < 32u; ++d)
    if ((pc_rd32(d, 0) & 0xFFFFu) == 0x8086u && (pc_rd32(d, 8) >> 16) == 0x0601u) {
      lpc = d;
      lpc_n = d == 0x1Fu ? 8u : 4u;
      return;
    }
}

static u32 irr_all(void) { return (pic_rd(0x20, 0x0A) | ((u32)pic_rd(0xA0, 0x0A) << 8)) & 0xFEF8u; } /* no timer, keyboard, cascade, clock */
static u32 irr_or(u32 us)
{
  u32 t = now32(), v = 0;
  do
    v |= irr_all();
  while (now32() - t < us);
  return v;
}
static u32 irr_and(u32 us)
{
  u32 t = now32(), v = 0xFFFFu;
  do
    v &= irr_all();
  while (now32() - t < us);
  return v;
}

static void routes_back(void)
{
  unsigned i;
  for (i = 0; i < lpc_n; ++i)
    pc_wr8(lpc, lpc_reg(i), rt[i]);
  out8(0x4D1, elcr1);
}
/* which PIRQ lines are active: each alone on IRQ n for a moment */
static u8 pirq_active(unsigned n)
{
  unsigned i, k;
  u8 v = 0;
  for (i = 0; i < lpc_n; ++i) {
    for (k = 0; k < lpc_n; ++k)
      pc_wr8(lpc, lpc_reg(k), (u8)(k == i ? n : 0x80u));
    out8(0x4D1, (u8)(elcr1 | (1u << (n - 8u))));
    wait_us(20);
    if (irr_and(50) & (1u << n))
      v |= (u8)(1u << i);
  }
  routes_back();
  return v;
}

/* The card's timer 1, for one interrupt.  A read before each write. */
#ifndef WIRE_CARD
static void g_w(u16 off, u8 v)
{
  u8 d;
  (void)p_r8(NULL, (u16)(alias + 0x246u), &d);
  (void)p_w8(NULL, (u16)(alias + 0x240u + off), v);
}
static u8 g_r(u16 off)
{
  u8 v = 0;
  (void)p_r8(NULL, (u16)(alias + 0x240u + off), &v);
  return v;
}
static void g_reg(u8 r, u8 v) { g_w(0x103, r); g_w(0x105, v); }
static void card_quiet(void) { g_reg(0x45, 0); g_w(8, 4); g_w(9, 0x60); g_w(9, 0x80); (void)g_r(6); }
/* A Sound Blaster: its DSP makes an interrupt when it is told to. */
static u8 s_r(u16 off)
{
  u8 v = 0;
  (void)p_r8(NULL, (u16)(alias + 0x220u + off), &v);
  return v;
}
static void s_w(u16 off, u8 v)
{
  (void)s_r(0xC);
  (void)p_w8(NULL, (u16)(alias + 0x220u + off), v);
  (void)s_r(0xC);
}
static void sb_quiet(void)
{
  unsigned i;
  s_w(6, 1);
  wait_us(10);
  s_w(6, 0);
  wait_us(300);
  for (i = 0; i < 20u && !(s_r(0xE) & 0x80u); ++i)
    wait_us(100);
  (void)s_r(0xA);
  (void)s_r(0xE);
}
static int sb_raise(void)
{
  unsigned i;
  for (i = 0; i < 100u && (s_r(0xC) & 0x80u); ++i)
    wait_us(10);
  s_w(0xC, 0xF2);
  return !stopped;
}
static void card_start(void)
{
  if (is_sb) {
    sb_quiet();
    return;
  }
  g_reg(0x4C, 0);
  wait_us(1000);
  g_reg(0x4C, 1);
  wait_us(1000);
  g_w(0, 0x0B);                       /* interrupt and DMA outputs on */
  g_reg(0x4C, 5);                     /* running, interrupts on, no sound */
  card_quiet();
}
static int card_raise(void)
{
  u32 t;
  if (is_sb)
    return sb_raise();
  g_reg(0x46, 0xF4);
  g_reg(0x45, 0x04);
  g_w(8, 4);
  g_w(9, 0x01);
  for (t = now32(); now32() - t < 100000u && !stopped;)
    if (g_r(6) & 0x04u)
      return 1;
  return 0;
}
static void card_end(void)
{
  if (is_sb) {
    sb_quiet();
    return;
  }
  card_quiet();
  g_reg(0x4C, 0);
  (void)g_r(6);
}
#endif

/* Finds the line and puts it on an IRQ that no game uses for the card.
   use = 0: only takes it away from the game's IRQ. */
static void wire_find(int use)
{
  gus_status *s = &lo->st;
  u32 none, up = 0;
  u8 q0 = 0, q1 = 0, old;
  unsigned i, t = 0;
  int pirq = -1, raised;
  g_ax = 0x900;                       /* interrupts off; AL = as they were */
  dpmi_();
  old = (u8)g_ax;
  lpc_find();
  elcr1 = in8(0x4D1);
  for (i = lpc_n; i-- > 0;) {
    rt[i] = pc_rd8(lpc, lpc_reg(i));
    /* an IRQ that is PCI's already */
    if (!(rt[i] & 0x80u) && (rt[i] & 15u) > MIDI_IRQ && (rt[i] & 15u) != 13u)
      t = rt[i] & 15u;
  }
  if (!t)
    for (i = 11; i > MIDI_IRQ && !t; --i) /* else one that nothing uses; IRQ 9 is the MIDI port's */
      if (in8(0xA1) & (1u << (i - 8u)))
        t = i;
  if (sh->net_port) {                 /* the network card may hold the line: off until its driver is called */
    uint8_t v;
    (void)p_r8(NULL, sh->net_port, &v);
    (void)p_w8(NULL, (u16)(sh->net_port + 8u), 0);
    (void)p_r8(NULL, sh->net_port, &v);
    sh->net_wait = 1;
  }
  card_start();
  none = irr_or(2000);
  if (lpc_n && t)
    q0 = pirq_active(t);
  raised = card_raise();
  if (raised) {
    wait_us(500);
    up = irr_and(500) & ~none;
    if (lpc_n && t)
      q1 = pirq_active(t);
  }
  card_end();
  for (i = lpc_n; i-- > 0;)
    if ((q1 & ~q0) & (1u << i))
      pirq = (int)i;
  if (pirq >= 0) {
    unsigned was = (rt[pirq] & 0x80u) ? 0 : rt[pirq] & 15u;
    s->w_pirq = (u8)(pirq + 1);
    s->w_was = (u8)was;
    if (was > MIDI_IRQ && was != 13u)
      t = was;
    if (use) {
      out8(0x4D1, (u8)(elcr1 | (1u << (t - 8u))));
      pc_wr8(lpc, lpc_reg((unsigned)pirq), (u8)t);
      wire.irq = (u8)t;
    } else if (was == irq_card || was == irq_sb) {
      pc_wr8(lpc, lpc_reg((unsigned)pirq), 0x80);
    }
  } else if (up) {
    for (i = 15; i > 2u; --i)
      if (up & (1u << i))
        t = i;
    s->w_was = (u8)t;
#ifdef GUS_SIM
    out8(t < 8u ? 0x4D0 : 0x4D1, (u8)(in8(t < 8u ? 0x4D0 : 0x4D1) | (1u << (t & 7u)))); /* an emulator's ISA card */
#endif
    if (use && t != irq_card && t != MIDI_IRQ && t != 13u && (in8(t < 8u ? 0x4D0 : 0x4D1) & (1u << (t & 7u))))
      wire.irq = (u8)t;
  }
  if (wire.irq) {
    wire.bit = (u8)(1u << (wire.irq & 7u));
    wire.port = wire.irq < 8u ? 0x21 : 0xA1;
    wire_mask(1);
  }
  if (old & 1u) {
    g_ax = 0x901;
    dpmi_();
  }
}

/* ---- caught accesses ---- */

static u32 one_port(u16 port, unsigned w, int out, u32 v)
{
  unsigned i;
  if (port == 0x60u) {
    if (!out && key_there)
      return key_code;
    v = uncaught(port, (u32)out, v);
    return v;
  }
  if (port >= 0x40u && port <= 0x43u) {
    u32 r = 0;
    for (i = 0; i < w; ++i) {
      if (out)
        pit_out((u16)(port + i), (u8)(v >> (i * 8u)));
      else if (port + i == 0x40u) {
        pit_rd ^= 1u;
        pit_rd_at = now32();
      }
      r |= (uncaught((u16)(port + i), (u32)out, (v >> (i * 8u)) & 0xFFu) & 0xFFu) << (i * 8u);
    }
    return r;
  }
  if (!isa8888_dosfront_owns(front, port)) { /* between two ranges that catch_all() made one */
    u32 r = 0;
    for (i = 0; i < w; ++i)
      r |= (uncaught((u16)(port + i), (u32)out, (v >> (i * 8u)) & 0xFFu) & 0xFFu) << (i * 8u);
    return r;
  }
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
  acct_in();
  wake_clock();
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
  acct_out();
}

/* QPI: AX = data, CX = what (bit 2 out, bit 3 word), DX = port */
void pm_rmport(rm_regs *r, u32 ret)
{
  u16 port = (u16)r->edx;
  acct_in();
  wake_clock();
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
  acct_out();
}

/* ---- the clock chip's tick ---- */

static void copy_stats(void)
{
  isa8888_stats s;
  gus_status *o = &lo->st;
  isa8888_get_stats(isa8888_dosfront_bridge(front), &s);
  if (is_sb) {
    o->sb_starts = s.sb_ses_starts;
    o->sb_card = s.sb_irq_card;
    o->sb_timed = s.sb_irq_timed;
    o->sb_pauses = s.sb_ring_pauses;
    o->sb_away = s.sb_ring_away_ms_max;
    o->sb_held = (u16)s.sb_ring_held;
    o->sb_w16 = s.sb16_w16_starts;
    o->sb_ch5 = s.sb16_ch5_starts;
    o->sb_ff = s.sb_mixer_ff;
    o->sb_switch = s.sb16_ch_switches;
  }
  if (is_sb && is_gus)
    isa8888_get_stats(isa8888_dosfront_bridge2(front), &s);
  isa8888_dosfront_get_stats(front, &o->f);
  o->uploads = s.ddma_arms;
  o->upload_bytes = (u32)s.dma_bytes;
  o->timeouts = s.ddma_timeouts;
  o->background = s.gus_async_uploads;
  o->joins = s.gus_async_joins;
  o->irqs = s.irqs_raised;
  o->pio = s.pio_uploads;
  o->uploads += s.pio_uploads;
  o->upload_bytes += (u32)s.pio_bytes;
  o->now_us = now32();
#ifdef GUS_QEMU
  sim_note(o->last, sizeof o->last);
#endif
}

void pm_timer(void *frame)
{
  u32 t = now32(), n = ++tick_n;
  int at_base;
  in_clock++;
  acct_in();
  at_base = depth((const u32 *)frame, t);
  lost_note(t);
  if (*(u8 *)LIN(0x4A0) & 1u) {
    /* the BIOS waits with this interrupt too (INT 15h 83h): its turn first,
       and it switches it off at the end */
    lo->st.bios_waits++;
    call_vector(old_rtc[0], old_rtc[1]);
    cmos_wr(0x8B, (u8)(cmos_rd(0x8B) | 0x40u));
    clock_ack();
  } else {
    clock_ack();
    out8(0xA0, 0x60);
    out8(0x20, 0x62);
  }
  timer_free(at_base, t);
  fdc_note();
  isa8888_dosfront_tick(front);
  (void)net_look();
  wire_tick();
  keys_tick();
  if (at_base)
    lost_repay();
  if ((n & 63u) == 0 && !in_tick) {
    in_tick = 1;
    copy_stats();
    in_tick = 0;
  }
  t = now32() - t;
  if (t > lo->st.max_tick_us)
    lo->st.max_tick_us = t;
  acct_out();
  /* Interrupts were off for all of it, or since the last tick inside it if the
     game's handler let some in. */
  t = now32();
  lost_since(tick_at + (n == tick_n ? 0 : tick_len), 1);
  if (n == tick_n)
    tick_len = t - tick_at;
  else {
    tick_at = t;
    tick_len = 0;
  }
  in_clock--;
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

static void say_ports(const gus_status *s)
{
  say("%s%s%s%s%s", (s->has & ISA8888_PGUS_OPL) ? "  AdLib at 388h\n" : "",
      (s->has & ISA8888_PGUS_TANDY) ? "  Tandy 3-voice at C0h, 1E0h and 2C0h\n" : "",
      (s->has & ISA8888_PGUS_CMS) ? "  CMS / Game Blaster at 220h\n" : "",
      (s->has & ISA8888_PGUS_MPU) ? "  MIDI at 330h, IRQ 2/9\n" : "",
      (s->has & ISA8888_PGUS_JOY) ? "  joystick at 201h\n" : "");
}

/* What games look for.  Without /dma16, D and H are the same channel: the card
   sends 16-bit sound over the 8-bit one. */
static void say_blaster(unsigned irq, unsigned dma, unsigned major, unsigned dma16)
{
  say("SET BLASTER=A220 I%u D%u%s T%u\n", irq, dma, major < 4u ? "" : dma16 ? " H5" : dma == 1u ? " H1" : " H3",
      major < 2u ? 1u : major == 2u ? 3u : major == 3u ? 4u : 6u);
}
static int show_set(void)
{
  const gus_status *s = resident();
  if (!s)
    return 1;
  if (!s->sb)
    return s->irq ? 0 : 3;
  say_blaster(s->irq, s->dma, s->sb, s->dma16);
  return 2;
}

static int show(void)
{
  const gus_status *s = resident();
  if (!s) {
    say("gus8888 is not loaded.\n");
    return 1;
  }
  if (s->sb)
    say("Sound Blaster on the ISA8888 for games: DSP %u.%02u at 220h, IRQ %u, DMA %u%s\n", s->sb, s->sb_minor, s->irq, s->dma,
        s->qpi ? "" : " (no QPI: protected-mode games only)");
  else if (s->irq)
    say("GUS on the ISA8888 for games: 240h, IRQ %u, DMA %u%s\n", s->irq, s->dma,
        s->qpi ? "" : " (no QPI: protected-mode games only)");
  else
    say("PicoGUS on the ISA8888 for games, in %s mode%s\n", isa8888_pgus_mode_name(s->mode),
        s->qpi ? "" : " (no QPI: protected-mode games only)");
  if (s->irq2)
    say("  and a GUS at 240h, IRQ %u, DMA %u\n", s->irq2, s->dma2);
  say_ports(s);
  say("caught accesses     %u from protected mode, %u from real mode, %u to the DMA chip\n", s->pm_ports, s->rm_ports,
      s->f.dma_accesses);
  if (s->p16_on)
    say("16-bit extenders    %u of those from real mode came through gus16, %u POPFs replaced\n", s->p16_ports, s->p16_popfs);
  if (s->has & ISA8888_PGUS_MPU)
    say("MIDI interrupts     %u\n", s->f.midi_irqs);
  if (s->sb) {
    say("sounds started      %u, %u block ends told by the card, %u by the clock\n", s->sb_starts, s->sb_card, s->sb_timed);
    if (s->sb_ff)
      say("mixer 82h gave FFh  %u times\n", s->sb_ff);
    if (s->dma16)
      say("16-bit sounds       %u, %u of them over the card's DMA %u; the channel changed %u times\n", s->sb_w16, s->sb_ch5, s->dma16, s->sb_switch);
    if (s->sb_pauses || s->sb_held)
      say("paused              %u times for the floppy, for %u ms at most; %u sounds waited for it\n", s->sb_pauses, s->sb_away, s->sb_held);
    if (s->irq2)
      say("GUS uploads         %u (%u KB), %u of them by the CPU, %u with no end; %u interrupts\n", s->uploads,
          s->upload_bytes / 1024u, s->pio, s->timeouts, s->f.irqs2);
    say("interrupts          %u, not possible at once %u times, not answered by the game %u times\n", s->f.irqs, s->f.irq_waits, s->f.irq_stays);
  } else if (s->irq) {
    say("uploads             %u (%u KB), %u in the background, %u waited for, %u by the CPU, %u with no end\n", s->uploads,
        s->upload_bytes / 1024u, s->background, s->joins, s->pio, s->timeouts);
    say("interrupts          %u, not possible at once %u times, not answered by the game %u times\n", s->f.irqs, s->f.irq_waits, s->f.irq_stays);
    if (s->w_irq)
      say("the card's own      %u on IRQ %u, %u with the card quiet again, %u did not come%s\n", s->w_came, s->w_irq, s->w_nobody,
          s->w_missed, s->w_given_up ? ": not used any more, the clock asks the card" : "");
    else
      say("the card's own      not used, the clock asks the card\n");
  }
  say("clock               %u ticks, %u while busy, the longest %u us, %u for the BIOS\n", s->f.ticks, s->f.busy_ticks,
      s->max_tick_us, s->bios_waits);
  if (s->woken)
    say("clock STOPPED       and started again %u times; found: %02X %02X %02X %02X %02X %02X %02X %02X\n", s->woken,
        s->woke[0], s->woke[1], s->woke[2], s->woke[3], s->woke[4], s->woke[5], s->woke[6], s->woke[7]);
  if (s->freed)
    say("timer stuck         and set free %u times\n", s->freed);
  say("timer interrupts    %u lost ones made up, one every %u us at last, changed %u times\n", s->made_up, s->pit_us, s->pit_sets);
  say("POPFDs replaced     %u\n", s->popfs);
  if (s->dma_at)
    say("the card's memory   at %u KB%s\n", s->dma_at >> 10, s->dma_at < 0xA0000u ? ", taken from DOS" : "");
  say("card accesses       %u, the slowest %u us\n", s->accesses, s->max_us);
  if (s->version >= 5u && share_open() && sh->fdc_turns)
    say("with the floppy     %u floppy transfers, %u uploads waited for one, %u went by the CPU then, %u accesses meanwhile\n",
        sh->fdc_turns, sh->deferred, sh->by_cpu, sh->during_fdc);
  if (s->keys_sent || s->n_keys)
    say("keys typed          %u\n", s->keys_sent);
  if (s->f.reentered || s->bad_mem)
    say("PROBLEM             %u accesses inside another one, %u reads of memory that is not there\n", s->f.reentered,
        s->bad_mem);
  if (s->last[0])
    say("last warning        %s\n", s->last);
  if (s->stopped)
    say("STOPPED: an access at %Xh took %u us. Power off at the wall for 30 seconds.\n", s->slow_port, s->slow_us);
  else if (s->version >= 5u && sh && sh->stopped)
    say("STOPPED: another driver had a slow access (fd8888 /s, ne8888 /s). Power off at the wall for 30 seconds.\n");
  return 0;
}

/* /k=seconds,code,code...  /g=seconds,seconds,code,code...  and  /c=name */
static int keys_or_check(const u8 *tail, int check, int play)
{
  static char arg[128];
  gus_status *s = resident();
  char *p, *end;
  u32 up, irq, own, t_o, i, sec, us, ticks, bios, busy, clock, to = 0, n_first, ports;
  if (!s) {
    if (check)
      say("FAIL  gus8888 is not loaded\n");
    else
      say("gus8888 is not loaded.\n");
    return 1;
  }
  memcpy(arg, tail + 1, tail[0] & 0x7Fu);
  arg[tail[0] & 0x7Fu] = 0;
  p = strchr(arg, '=') + 1;
  s->n_keys = 0;
  for (i = bios_ticks(); bios_ticks() - i < 3u;) { /* the counts are copied 16 times a second */
  }
  up = s->uploads - s->m_uploads;
  irq = s->f.irqs - s->m_irqs;
  own = s->w_came - s->m_wire;
  t_o = s->timeouts - s->m_timeouts;
  us = s->now_us - s->m_now;
  bios = bios_ticks();
  ticks = bios - s->m_bios;           /* less than none: midnight */
  sec = us / 1000000u;
  busy = (s->busy_us - s->m_busy) / (us / 100u + 1u);
  clock = us > 1000000u && ticks < 0x100000u ? (u32)((u64)ticks * 54925u / (us / 100u)) : 100u;
  s->m_bios = bios;
  s->m_busy = s->busy_us;
  s->m_now = s->now_us;
  s->m_uploads = s->uploads;
  s->m_irqs = s->f.irqs;
  s->m_timeouts = s->timeouts;
  s->m_wire = s->w_came;
  s->m_ticks = s->f.ticks;
  ports = s->f.ins + s->f.outs - s->m_ports;
  s->m_ports += ports;
  if (check && !s->irq) {             /* ports only */
    int bad = !ports || s->stopped || s->f.reentered;
    say("%s  %-24s %u accesses in %u s, slowest %u us, driver %u%% of the time, the PC's clock at %u%%%s\n",
        bad ? "FAIL" : "PASS", p, ports, sec, s->max_us, busy, clock, s->stopped ? ", STOPPED: power off" : "");
    return bad ? 5 : 0;
  }
  if (check && s->sb) {
    u32 n = s->sb_starts - s->m_starts;
    int bad = !n || !irq || s->stopped || s->f.reentered || s->bad_mem;
    s->m_starts = s->sb_starts;
    say("%s  %-24s %u sounds started, %u interrupts in %u s, slowest access %u us, driver %u%% of the time, the PC's clock at %u%%%s\n",
        bad ? "FAIL" : "PASS", p, n, irq, sec, s->max_us, busy, clock, s->stopped ? ", STOPPED: power off" : "");
    return bad ? 5 : 0;
  }
  s->m_starts = s->sb_starts;
  if (check) {
    int bad = !up || !irq || t_o || s->stopped || s->f.reentered || s->bad_mem;
    say("%s  %-24s %u uploads, %u with no end, %u interrupts (%u from the card's own line) in %u s, slowest access %u us, "
        "driver %u%% of the time, the PC's clock at %u%%%s\n", bad ? "FAIL" : "PASS", p, up,
        t_o, irq, own, sec, s->max_us, busy, clock, s->stopped ? ", STOPPED: power off" : "");
    return bad ? 5 : 0;
  }
  sec = strtoul(p, &end, 10);
  if (play && *end == ',')
    to = strtoul(end + 1, &end, 10);
  for (i = 0; *end == ',' && i < sizeof s->key; ++i)
    s->key[i] = (u8)strtoul(end + 1, &end, 16);
  n_first = i;
  if (play && *end == '+') {
    char *q = end;
    do
      s->key[i++] = (u8)strtoul(q + 1, &q, 16);
    while (*q == ',' && i < sizeof s->key);
    end = q;
  }
  s->each = 0;
  if (play && *end == '-')
    s->each = (u8)strtoul(end + 1, &end, 16);
  if (!i || *end > ' ' || (play && to <= sec)) {
    say(play ? "For example: gus8888 /g=5,60,44,15\n" : "For example: gus8888 /k=30,44,15\n");
    return 1;
  }
  s->key_pos = 0;
  s->keys_sent = 0;
  s->key_wait = sec * TICK_HZ;
  s->play = play ? (to - sec) * TICK_HZ : 0;
  s->first_pos = 0;
  s->n_first = (u8)(i - n_first);
  s->n_keys = (u8)n_first;            /* last: from here on it counts */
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

/* `it8dos setup` ran this boot, and the bridges pass the port block.  Reads only.
   *open: isa8888_setup_state's. */
static int is_set_up(int *open)
{
  isa8888_setup_ops op;
  isa8888_pci_node n[ISA8888_PATH_MAX];
  isa8888_bridge_plan pl;
  unsigned up = 0, i;
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  if (isa8888_setup_state(&op, alias, open) != ISA8888_SETUP_READY || (cfg_rd32(bus, dev, fn, 4) & 7u) != 7u)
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

/* ---- what the PicoGUS has in its present mode ---- */

static isa8888_found pg;
static u8 want_joy, want_sb, want_both, want_16;

/* A Sound Blaster at 220h?  With its IRQ and DMA channel, if its mixer says. */
static int sb_find(void)
{
  u8 v;
  if (isa8888_find_sb(&be, alias, &pg) || !pg.sb)
    return 0;
  if (pg.sb_major >= 4u) {
    s_w(4, 0x80);
    v = s_r(5) & 0x0Fu;
    pg.sb_irq = v == 2u ? 5u : v == 4u ? 7u : v == 8u ? 10u : 0u;
  }
  return !stopped;
}

/* The ports to catch, as the card says it has them. */
/* With "setup scsi" the PicoGUS's control port is closed and cannot be asked: is there MIDI
   at 330h, and nothing else in the 16 ports from there? */
static void midi_port(isa8888_config *cfg)
{
  const u16 hp = isa8888_setup_port(alias, 0x330);
  isa8888_mpu m;
  u8 v = 0xFF;
  int i;
  if (sh->scsi320) {
    say("No MIDI in this boot: the SCSI card at 320h has the port 330h too.\n");
    return;
  }
  for (i = 2; i < 16; ++i)
    if (be.port_read(be.ctx, (u16)(hp + i), &v) != 0 || v != 0xFFu)
      return;
  if (be.port_read(be.ctx, (u16)(hp + 1u), &v) != 0 || v == 0xFFu)
    return;
  if (isa8888_mpu_open(&be, hp, &m) != 0 || isa8888_mpu_close(&be, hp) != 0)
    return;
  sh->midi = 1;
  isa8888_config_add_range(cfg, 0x330, 0x331, hp);
  cfg->midi_irq = MIDI_IRQ;
  lo->st.has = ISA8888_PGUS_MPU;
}
static void pgus_ports(isa8888_config *cfg)
{
  const u16 ctrl = isa8888_setup_port(alias, 0x1D0);
  unsigned has = isa8888_pgus_has(isa8888_pgus_mode_now(pg.pgus_fw, pg.pgus_mode)), on = 0;
  u16 v = 0;
#define HP(p) isa8888_setup_port(alias, (p))
#define AT(cmd, port) (isa8888_pgus_get(&be, ctrl, (cmd), &v) == 0 && v == (port))
  if (has & ISA8888_PGUS_MPU) {
    if (sh->scsi320) {
      say("No MIDI in this boot: the SCSI card at 320h has the port 330h too.\n");
    } else if (AT(ISA8888_PGUS_SET_MPUPORT, 0x330)) {
      sh->midi = 1;
      isa8888_config_add_range(cfg, 0x330, 0x331, HP(0x330));
      cfg->midi_irq = MIDI_IRQ;
      on |= ISA8888_PGUS_MPU;
    } else {
      say("The PicoGUS's MIDI port is off or not at 330h: left alone.\n");
    }
  }
  if ((has & ISA8888_PGUS_OPL) && !(has & ISA8888_PGUS_CD)) {
    if (AT(ISA8888_PGUS_SET_OPLPORT, 0x388)) {
      isa8888_config_add_range(cfg, 0x388, 0x38B, HP(0x388));
      on |= ISA8888_PGUS_OPL;
    } else {
      say("The PicoGUS's AdLib is not at 388h: left alone.\n");
    }
  }
  if (has & ISA8888_PGUS_TANDY) {
    if (AT(ISA8888_PGUS_SET_TANDYPORT, 0x2C0)) {
      /* the three places where games look for the chip */
      isa8888_config_add_range(cfg, 0x0C0, 0x0C7, HP(0x2C0));
      isa8888_config_add_range(cfg, 0x1E0, 0x1E7, HP(0x2C0));
      isa8888_config_add_range(cfg, 0x2C0, 0x2C7, HP(0x2C0));
      on |= ISA8888_PGUS_TANDY;
    } else {
      say("The PicoGUS's Tandy chip is not at 2C0h: left alone.\n");
    }
  }
  if (has & ISA8888_PGUS_CMS) {
    if (AT(ISA8888_PGUS_SET_CMSPORT, 0x220)) {
      isa8888_config_add_range(cfg, 0x220, 0x22F, HP(0x220));
      on |= ISA8888_PGUS_CMS;
    } else {
      say("The PicoGUS's CMS is not at 220h: left alone.\n");
    }
  }
  if (want_joy && (has & ISA8888_PGUS_JOY)) {
    /* off after each start of the card */
    if (isa8888_pgus_set8(&be, ctrl, ISA8888_PGUS_SET_JOY, 1) == 0) {
      isa8888_config_add_range(cfg, 0x201, 0x201, HP(0x201));
      on |= ISA8888_PGUS_JOY;
    }
  }
#undef AT
#undef HP
  lo->st.has = (u8)on;
}

/* 64 KB for the card's DMA, below 16 MB and inside one 64 KB page.  From XMS;
   128 KB are taken so that a whole page is in them. */
/* what "it8dos dma" kept for us before HDPMI took the memory (it8dma.h): its address, or 0 */
static u32 dma_kept(void)
{
  rm_regs r;
  const u8 *l, *h;
  u32 at;
  unsigned n;
  memset(&r, 0, sizeof r);
  r.eax = 0x4309;
  if (rm_int(0x2F, &r) || (r.eax & 0xFFu) != 0x43u)
    return 0;
  l = (const u8 *)LIN(((u32)r.es << 4) + (r.ebx & 0xFFFFu));
  h = (const u8 *)LIN(((u32)*(const u16 *)(l + 6) << 4) + *(const u16 *)(l + 4));
  for (n = *(const u16 *)(l + 2); n && l[1] >= 10u; --n, h += l[1]) {
    at = *(const u32 *)(h + 2);
    if (h[0] != 2u || !h[1] || *(const u32 *)(h + 6) != IT8DMA_KB || at + IT8DMA_KB > IT8DMA_LIMIT_KB)
      continue;
    at <<= 10;
    g_ax = 0x800;
    g_bx = (at + IT8DMA_NAME_AT) >> 16;
    g_cx = (at + IT8DMA_NAME_AT) & 0xFFFFu;
    g_si = 0;
    g_di = 16;
    dpmi_();
    if (!g_cf && !memcmp(LIN((g_bx << 16) | (g_cx & 0xFFFFu)), IT8DMA_NAME, 8))
      return at;
  }
  return 0;
}

/* 128 KB from the XMS driver: the address, or 0 if they are above 16 MB */
static u32 dma_xms(void)
{
  rm_regs r;
  u32 entry, phys, h;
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
  r.edx = IT8DMA_KB;
  if (rm_far(entry, &r) || (u16)r.eax != 1u)
    return 0;
  h = r.edx & 0xFFFFu;
  r.eax = 0x0C00;                     /* lock: DX = its handle */
  if (!rm_far(entry, &r) && (u16)r.eax == 1u) {
    phys = (r.edx << 16) | (r.ebx & 0xFFFFu);
    if (phys + IT8DMA_KB * 1024u <= 0x1000000u)
      return phys;
    r.eax = 0x0D00;                   /* too high for the card: give it back */
    r.edx = h;
    (void)rm_far(entry, &r);
  }
  r.eax = 0x0A00;
  r.edx = h;
  (void)rm_far(entry, &r);
  return 0;
}

static u32 dos_mem(u32 paras)         /* its segment, or 0 */
{
  rm_regs r;
  memset(&r, 0, sizeof r);
  r.eax = 0x4800;
  r.ebx = paras;
  return rm_int(0x21, &r) || (r.flags & 1u) ? 0 : r.eax & 0xFFFFu;
}

/* The last resort: 64 KB of DOS memory at a 64 KB boundary.  The address, or 0. */
static u32 dma_low(void)
{
  rm_regs r;
  u32 seg = dos_mem(1), pad = 0, at;
  memset(&r, 0, sizeof r);
  if (!seg)
    return 0;
  r.eax = 0x4900;
  r.es = (u16)seg;
  (void)rm_int(0x21, &r);
  at = (seg + 0xFFFu) & 0xF000u;      /* free memory starts at seg - 1 */
  if (at > seg + 1u)
    pad = dos_mem(at - seg - 1u);
  else if (at == seg + 1u)
    return 0;
  seg = dos_mem(0x1000);
  if (pad) {
    memset(&r, 0, sizeof r);
    r.eax = 0x4900;
    r.es = (u16)pad;
    (void)rm_int(0x21, &r);
  }
  if (seg & 0xFFFu || seg >= 0xA000u) {
    if (seg) {
      memset(&r, 0, sizeof r);
      r.eax = 0x4900;
      r.es = (u16)seg;
      (void)rm_int(0x21, &r);
    }
    return 0;
  }
  return seg << 4;
}

static int dma_alloc(void)
{
  u32 phys = dma_kept();
  if (!phys)
    phys = dma_xms();
  if (!phys) {
    phys = dma_low();
    if (phys) {
      dma = (u8 *)LIN(phys);
      dma_phys = phys;
      say("No extended memory below 16 MB is free: 64 KB of DOS memory are used for the card's DMA.\n");
      return 1;
    }
    return 0;
  }
  phys = (phys + 0xFFFFu) & 0xFFFF0000u;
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

static const struct { u16 first, n; } dma_ports[] = { { 0x00, 16 }, { 0x81, 3 }, { 0x87, 1 }, { 0x8B, 1 }, { 0xC0, 32 } };
static unsigned n_dma_ports = 3;      /* 5 with a 16-bit channel */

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

/* HDPMI catches 8 ranges at most, and they can be more: then the two closest become one, and what lies
   between them goes on to the PC.  Until 2026-12-27 the ninth, the timer's, was not caught, and nobody
   knew: lost timer interrupts were not made up, and games ran slowly. */
#define PM_RANGES 8u
static u16 pm_at[24][2];              /* the first and the last port */
static unsigned pm_n;
static void catch_add(u16 first, u16 n)
{
  unsigned i;
  for (i = pm_n++; i && pm_at[i - 1u][0] > first; --i) {
    pm_at[i][0] = pm_at[i - 1u][0];
    pm_at[i][1] = pm_at[i - 1u][1];
  }
  pm_at[i][0] = first;
  pm_at[i][1] = (u16)(first + n - 1u);
}

static int catch_all(void)
{
  unsigned i, k;
  while (pm_n > PM_RANGES) {
    for (i = k = 1; i < pm_n; ++i)
      if (pm_at[i][0] - pm_at[i - 1u][1] < pm_at[k][0] - pm_at[k - 1u][1])
        k = i;
    pm_at[k - 1u][1] = pm_at[k][1];
    for (--pm_n; k < pm_n; ++k) {
      pm_at[k][0] = pm_at[k + 1u][0];
      pm_at[k][1] = pm_at[k + 1u][1];
    }
  }
  for (i = 0; i < pm_n; ++i)
    if (!catch_pm(pm_at[i][0], (u16)(pm_at[i][1] - pm_at[i][0] + 1u)))
      return 0;
  return 1;
}

static int qpi(u16 ax, u16 dx, rm_regs *r)
{
  r->eax = ax;
  r->edx = dx;
  return rm_far(qpi_entry, r) || (r->flags & 1u) ? 0 : 1;
}

static void p16_add(u16 first, u16 n)
{
  gus_status *s = &lo->st;
  if (s->p16_n < P16_MAX) {
    s->p16[s->p16_n][0] = first;
    s->p16[s->p16_n++][1] = n;
  }
}

/* Jemm's QPIEMU: real-mode programs */
static int catch_rm(const isa8888_config *cfg, unsigned n)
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
  for (; n--; ++cfg)
    for (i = 0; i < (unsigned)cfg->n_ranges; ++i) {
      for (k = cfg->ranges[i].guest_first; k <= cfg->ranges[i].guest_last; ++k)
        qpi(0x1A09, (u16)k, &r);
      p16_add(cfg->ranges[i].guest_first, (u16)(cfg->ranges[i].guest_last - cfg->ranges[i].guest_first + 1u));
    }
  for (i = 0; (is_gus || is_sb) && i < n_dma_ports; ++i) {
    for (k = 0; k < dma_ports[i].n; ++k)
      qpi(0x1A09, (u16)(dma_ports[i].first + k), &r);
    p16_add(dma_ports[i].first, dma_ports[i].n);
  }
  lo->p16_at = (u16)((u32)&lo->st.p16_call - (u32)lo); /* where gus16 finds this */
  lo->st.p16_call = rm_cb;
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
  if (i < 4 || v[0] != 0x240ul || (v[1] != 1ul && v[1] != 3ul) || (v[3] != 5ul && v[3] != 7ul && v[3] != 3ul && v[3] != 11ul && v[3] != 12ul)) {
    say("ULTRASND must be 240,1,1,5,5 (DMA 1 or 3, IRQ 3, 5, 7, 11 or 12).\n");
    return 0;
  }
  dma_card = (u8)v[1];
  irq_card = (u8)v[3];
  return 1;
}

/* BLASTER=A220 I5 D1 ...: the IRQ is the game's choice, the DMA channel is the
   card's, and an old card cannot say which. */
static int sb_settings(void)
{
  const char *b = env_get("BLASTER");
  u8 irq = 0, d = 0;
  for (; b && *b; ++b) {
    if ((*b == 'I' || *b == 'i') && b[1])
      irq = (u8)strtoul(b + 1, NULL, 10);
    else if ((*b == 'D' || *b == 'd') && b[1])
      d = (u8)strtoul(b + 1, NULL, 10);
  }
  if (irq == 5u || irq == 7u || irq == 10u)
    irq_sb = irq;
  else
    irq_sb = 5u;                      /* whatever the card has: its line is not asked.  Not 7: Doom asks the
                                         interrupt controller whether a 7 is real, and gets no for a call */
  dma_sb = pg.sb_dma ? pg.sb_dma : d == 3u || (!d && want_both) ? 3u : 1u;
  irq_card = irq_sb;
  dma_card = dma_sb;
  return dma_sb == 1u || dma_sb == 3u;
}

static int has_word(const char *cmd, unsigned n, const char *w)
{
  unsigned k = strlen(w), i;
  for (i = 0; i + k <= n; ++i)        /* the whole word: /s is not in /sb */
    if (!memicmp(cmd + i, w, k) && (w[k - 1u] == '=' || i + k == n || (u8)cmd[i + k] <= ' '))
      return 1;
  return 0;
}

/* Resident: back to real mode by the host's raw switch, then DOS keeps the
   low-memory part.  The host stays, and so does everything of ours in it. */
static void stay(u32 low_lin)
{
  u32 seg = low_lin >> 4, sp = 24u + 720u;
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
  static isa8888_config cfgs[2];      /* two cards: the Sound Blaster and the GUS */
  isa8888_config *cfg = cfgs, *cf;
  static isa8888_backend sb_be, gus_be;
  static isa8888_pair *pair;
  static isa8888_dosfront_env env;
  const u8 *tail;
  const char *a;
  unsigned i;
  int poll, opened = ISA8888_OPEN_PGUS;
  u8 v = 0;
  rm_regs r;

  (void)selflat;
  base = our_base;
  lo = (low *)LIN(low_lin);
  tail = (const u8 *)LIN(((u32)lo->psp << 4) + 0x80u);
  if (has_word((const char *)tail + 1, tail[0], "/s"))
    return show();
  if (has_word((const char *)tail + 1, tail[0], "/set"))
    return show_set();
  if (has_word((const char *)tail + 1, tail[0], "/k="))
    return keys_or_check(tail, 0, 0);
  if (has_word((const char *)tail + 1, tail[0], "/g="))
    return keys_or_check(tail, 0, 1);
  if (has_word((const char *)tail + 1, tail[0], "/c="))
    return keys_or_check(tail, 1, 0);
  poll = has_word((const char *)tail + 1, tail[0], "/p");
  want_joy = (u8)has_word((const char *)tail + 1, tail[0], "/joy");
  want_sb = (u8)has_word((const char *)tail + 1, tail[0], "/sb");
  want_both = (u8)has_word((const char *)tail + 1, tail[0], "/both");
  want_16 = (u8)has_word((const char *)tail + 1, tail[0], "/dma16");
  want_sb |= want_both | want_16;
  for (i = 1; i <= tail[0] && tail[i] <= ' '; ++i) {      /* `gus8888 %1 %2` in a batch file without either */
  }
  if (i <= tail[0] && !poll && !want_joy && !want_sb) {
    say("gus8888: a GUS, a Sound Blaster, or a PicoGUS in any mode but USB, on the ISA8888 for games on real DOS\n"
        "  it8dos setup         first, once after the PC was switched on\n"
        "  hdpmi32i -r -x       the program it works through\n"
        "  gus8888              load it\n"
        "  gus8888 /s           what it did so far\n"
        "  gus8888 /k=30,44,15  in 30 seconds, type these scan codes into the game\n"
        "  gus8888 /g=5,60,44,15  from 5 to 60 seconds run and fire, then type these\n"
        "  gus8888 /c=DOOM      PASS or FAIL for what it did since the last /k or /c\n"
        "  gus8888 /p           load it without the card's real interrupt\n"
        "  gus8888 /joy         load it with the PicoGUS's joystick port\n"
        "  gus8888 /sb          load it for the Sound Blaster, with a GUS next to it\n"
        "  gus8888 /dma16       the same for a Sound Blaster 16 whose 16-bit sound is to use DMA 5\n"
        "  gus8888 /both        load it for a GUS and a Sound Blaster in the same game\n"
        "  gus8888 /set         the SET BLASTER line, for a batch file\n"
        "To take it out, restart the PC.\n");
    return has_word((const char *)tail + 1, tail[0], "/?") ? 0 : 1;
  }
  if (resident()) {
    say("gus8888 is loaded already.\n");
    return 0;
  }
  a = env_get("IT8ALIAS");
  if (a && *a)
    alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  if (vendor_entry("HDPMI", hdpmi_entry) != 0) {
    say("The DPMI host is not HDPMI32I. Load HDPMI32I -r -x and no other.\n");
    return 1;
  }
  memset(&r, 0, sizeof r);
  r.eax = 0xD800;                     /* fd8888 answers here */
  if (!rm_int(0x13, &r) && (u16)r.eax == 0x8888u && (u16)r.ebx < 0x0200u) {
    say("This fd8888 is an old one that does not share the card. Take it out first: fd8888 /u\n");
    return 1;
  }
  memset(&r, 0, sizeof r);
  r.eax = 0xD889;                     /* pg8888, the PicoGFX driver, works from another CPU core */
  if (!rm_int(0x2F, &r) && (u16)r.eax == 0x5047u) {
    say("pg8888 has this ISA8888 for itself. Restart the PC without it.\n");
    return 1;
  }
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\n");
    return 1;
  }
  if (!share_open()) {
    say("Not enough memory, or drivers of different versions. Use gus8888 and fd8888 from the same build.\n");
    return 1;
  }
#ifdef GUS_QEMU
  if (env_get("PGSHUT"))              /* as in a boot with "setup scsi" */
    opened = 0;
#endif
#ifndef GUS_SIM
  if (!find_it8888()) {
    say("No IT8888 on the PCI bus.\n");
    return 1;
  }
  if (!is_set_up(&opened)) {
    say("The card is not set up in this boot. Run it8dos setup first.\n");
    return 1;
  }
#endif

  pl.io_read8 = p_r8;
  pl.io_write8 = p_w8;
  pl.io_read16 = p_r16;
  pl.io_write16 = p_w16;
  pl.io_write32 = p_w32;
  pl.cfg_read = p_cfr;
  pl.cfg_write = p_cfw;
  pl.ticks_us = p_ticks;
  pl.sleep_ms = p_sleep;
  so.stop_on_slow = 1;
  /* first the PicoGUS's own port, without any DMA: which mode is it in? */
  if (isa8888_svc_open(&svc, &pl, &so) != ISA8888_SVC_OK) {
    say("The IT8888 does not answer.\n");
    return 1;
  }
  isa8888_svc_backend(&svc, &be);
  if ((opened & ISA8888_OPEN_PGUS) && isa8888_find_pgus(&be, alias, &pg)) {
    say("The card took too long to answer. Power off at the wall for 30 seconds.\n");
    return 1;
  }
  if (pg.pgus) {
    lo->st.mode = (u8)isa8888_pgus_mode_now(pg.pgus_fw, pg.pgus_mode);
    is_gus = lo->st.mode == ISA8888_PGUS_MODE_GUS;
    if (!isa8888_pgus_has(lo->st.mode)) {
      say("The PicoGUS is in %s mode, which gus8888 does not play. it8dos mode gus changes it.\n",
          isa8888_pgus_mode_name(lo->st.mode));
      return 1;
    }
  } else if (want_joy) {
    say("/joy: no PicoGUS says it is there. Its joystick port is left alone.\n");
  }
  if (!pg.pgus && !want_sb) {
    if (be.port_read(be.ctx, (u16)(alias + 0x246u), &v) == 0 && v == 0xFFu)
      want_sb = 1;                    /* no GUS: is there a Sound Blaster? */
  }
  if ((want_sb || !is_gus) && !(isa8888_pgus_has(lo->st.mode) & ISA8888_PGUS_CMS)) {
    is_sb = (u8)sb_find();
    if (is_sb) {
      if (want_both && !is_gus) {
        say("/both: the PicoGUS must be in GUS mode, next to a Sound Blaster card. it8dos mode gus changes it.\n");
        return 1;
      }
      if (want_16 && (want_both || pg.sb_major != 4u || lo->st.mode == ISA8888_PGUS_MODE_SB)) {
        say("/dma16: %s. 16-bit sound goes over the 8-bit channel.\n",
            want_both ? "not with a GUS in the same game" : "this is no Sound Blaster 16");
        want_16 = 0;
      }
      is_gus = want_both;
      if (!sb_settings()) {
        say("The Sound Blaster's DMA channel must be 1 or 3.\n");
        return 1;
      }
    } else if (lo->st.mode == ISA8888_PGUS_MODE_SB || (want_sb && pg.pgus)) {
      say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\n"
                  : "No Sound Blaster answers at 220h.\n");
      return 1;
    }
  }
  isa8888_config_defaults(cfg, is_sb ? ISA8888_CARD_SB : is_gus ? ISA8888_CARD_GUS : ISA8888_CARD_GENERIC);
  if (is_sb && is_gus)
    isa8888_config_defaults(++cfg, ISA8888_CARD_GUS);
  if (pg.pgus)
    pgus_ports(cfg);
  else if (!(opened & ISA8888_OPEN_PGUS))
    midi_port(cfg);
  if (stopped) {
    say("The card took too long to answer. Power off at the wall for 30 seconds.\n");
    return 1;
  }
  if (!is_gus && !is_sb)
    goto front_end;

  if (is_gus && !settings())
    return 1;
  if (is_gus && is_sb && (dma_sb == dma_card || irq_sb == irq_card)) {
    say("Two cards need two %s: both have %u. See BLASTER and ULTRASND.\n", dma_sb == dma_card ? "DMA channels" : "IRQs",
        dma_sb == dma_card ? dma_card : irq_card);
    return 1;
  }
  if (!dma_alloc()) {
    say("No memory below 16 MB for the card's DMA. Restart the PC, and run it8dos dma after jemmex\n"
        "and before hdpmi32i, as gusload does.\n");
    return 1;
  }
  so.channel_allow = (u8)(1u << dma_card | (is_sb ? 1u << dma_sb : 0u));
  pl.dma_size = 0x10000u;
  pl.dma_phys = dma_phys;
  pl.dma_write = p_dmaw;
  if (isa8888_svc_open(&svc, &pl, &so) != ISA8888_SVC_OK) {
    say("The IT8888 does not answer.\n");
    return 1;
  }
  isa8888_svc_backend(&svc, &be);
  svc_arm = be.ddma_arm_start;
  svc_finish = be.ddma_finish;
  be.ddma_arm_start = t_arm;
  be.ddma_finish = t_finish;
  be.arm_ready = t_ready;
  be.arm_stuck = t_stuck;
  svc_ring = be.ddma_arm_ring;
  be.ddma_arm_ring = NULL;            /* it would keep the turn for good */

  if (is_sb) {
    be.ddma_arm_ring = t_ring;        /* ... but this one gives it back */
    be.dma_wanted = t_wanted;
    be.ring_ready = t_ring_ready;
    cfgs[0].irq = irq_sb;
    cfgs[0].dma = dma_sb;
    if (want_16) {                    /* the card is asked in its mixer first; if it says no, over the 8-bit one */
      cfgs[0].dma16 = 5;
      n_dma_ports = 5;
    }
    cfgs[0].sb_ring = 1;              /* as DOSBox-X's defaults */
    cfgs[0].sb_mixer_restore = 1;
    cfgs[0].sb_clock_steer = 1;
    cfgs[0].sb_mixer_0e_restore = 1;
    cfgs[0].sb_lag_us = SB_LAG_US;
    cfgs[0].sb_lag_final = 1;
#ifdef GUS_QEMU
    cfgs[0].sb_tap = 1;
#endif
    isa8888_config_add_range(cfgs, 0x220, 0x22F, (u16)(alias + 0x220u));
    isa8888_config_add_range(cfgs, 0x388, 0x38B, (u16)(alias + 0x220u));
    if (!is_gus) {
      wire_find(0);                   /* only away from the game's IRQ */
      goto front_end;
    }
  }
  cfg->irq = irq_card;
  cfg->dma = dma_card;
  cfg->gus_upload_ddma = 1;           /* as DOSBox-X's defaults */
  cfg->gus_async = 1;
  cfg->gus_reg_gap_us = 50;
  cfg->gus_pio_max = PIO_MAX;         /* the CPU is quicker than DMA there */
  cfg->gus_pio_slice_us = SLICE_US;   /* next to a playing Sound Blaster */
  isa8888_config_add_range(cfg, 0x240, 0x24F, (u16)(alias + 0x240u));
  isa8888_config_add_range(cfg, 0x340, 0x347, (u16)(alias + 0x340u));
  if (be.port_read(be.ctx, (u16)(alias + 0x246u), &v) || v == 0xFFu) {
    say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\n"
                : "No GUS answers at 240h. A PicoGUS must be in GUS mode.\n");
    return 1;
  }
  {
    /* DMA with nobody on the request line can freeze the PC */
    u8 seen[4];
    int k = isa8888_gf1_check(&be, (u16)(alias + 0x240u), seen);
    if (k > 0) {
      say("The GUS answers at 240h, but %s (%02X %02X %02X %02X).\nPower off at the wall for 30 seconds.\n",
          k == 2 ? "not at 340h: another card has these ports" : "its memory does not", seen[0], seen[1], seen[2], seen[3]);
      return 1;
    }
  }
  wire_find(!poll && !is_sb);         /* with two cards the clock asks both */
  if (stopped) {
    say("The card took too long to answer. Power off at the wall for 30 seconds.\n");
    return 1;
  }
front_end:
  midi_vec[0] = midi_now(0);
  midi_vec[1] = midi_now(1);
  env.guest_us = f_us;
  env.irq_open = f_irq_open;
  env.irq_call = f_irq_call;
  env.mem_read = f_mem_read;
  env.log = f_log;
  if (is_gus || is_sb) {
    env.port_in = f_port_in;
    env.port_out = f_port_out;
  }
  if (is_gus) {
    env.job_start = f_job_start;
    env.job_done = f_job_done;
  }
  if (is_gus && is_sb) {
    /* while the Sound Blaster plays, the DMA is its own: uploads go by the CPU */
    if (!isa8888_pair_open(&pair, &be, (u16)(alias + 0x240u), IT8SH_PACE_SB_US, &sb_be, &gus_be)) {
      sb_be.dma_wanted = t_wanted;
      sb_be.ring_ready = t_ring_ready;
      gus_be.arm_ready = t_ready;
      gus_be.arm_stuck = t_stuck;
      front = isa8888_dosfront_create(&cfgs[0], &sb_be, &env);
      if (front && isa8888_dosfront_add(front, &cfgs[1], &gus_be))
        front = NULL;
    }
  } else {
    front = isa8888_dosfront_create(cfg, &be, &env);
  }
  if (!front) {
    say("The card's code did not start (memory?).\n");
    return 1;
  }

  /* from here on it stays */
  for (cf = cfgs; cf <= cfg; ++cf)
    for (i = 0; i < (unsigned)cf->n_ranges; ++i)
      catch_add(cf->ranges[i].guest_first, (u16)(cf->ranges[i].guest_last - cf->ranges[i].guest_first + 1u));
  for (i = 0; (is_gus || is_sb) && i < n_dma_ports; ++i)
    catch_add(dma_ports[i].first, dma_ports[i].n);
  catch_add(0x60, 1);
  catch_add(0x40, 4);
  if (!catch_all()) {
    say("This HDPMI cannot catch the ports. The file must be HDPMI32I.EXE, with the I.\n");
    return 1;
  }
  {
    pm_regs q;
    memset(&q, 0, sizeof q);
    q.eax = 9;                        /* tell us of each CLI */
    q.ecx = selcode;
    q.edx = (u32)cli;
    hdpmi_call(&q);
  }
  g_ax = 0x204;
  g_bx = 9;
  dpmi_();
  key_vec0[0] = g_dx;
  key_vec0[1] = g_cx & 0xFFFFu;
  g_ax = 0x204;
  g_bx = 8;
  dpmi_();
  key_vec0[2] = g_dx;
  key_vec0[3] = g_cx & 0xFFFFu;
  lo->st.version = ST_VERSION;
  lo->st.dma_at = dma_phys;
  lo->st.sb = is_sb ? pg.sb_major : 0;
  lo->st.sb_minor = pg.sb_minor;
  lo->st.dma16 = svc.ch16;            /* 0 = not possible: the log line says why */
  if (is_gus || is_sb) {
    lo->st.irq = irq_card;
    lo->st.dma = dma_card;
  }
  if (is_gus && is_sb) {
    lo->st.irq = irq_sb;
    lo->st.dma = dma_sb;
    lo->st.irq2 = irq_card;
    lo->st.dma2 = dma_card;
  }
  lo->st.qpi = (u8)catch_rm(cfgs, (unsigned)(cfg - cfgs) + 1u);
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
  if (wire.irq) {
    g_ax = 0x205;
    g_bx = vec_of(wire.irq);
    g_cx = selcode;
    g_dx = (u32)int_wire;
    dpmi_();
    isa8888_set_irq_line(isa8888_dosfront_bridge(front), 2);
    wire.on = 1;
    wire.check_at = now32();
    lo->st.w_irq = wire.irq;
    wire_mask(0);
  }
  sh->gus = 1;
  rtc_on();
  if (is_gus && is_sb)
    say("Two cards on the ISA8888 are there for games now: a Sound Blaster (DSP %u.%02u) at 220h, IRQ %u, DMA %u, with AdLib\n"
        "at 388h, and a GUS at 240h, IRQ %u, DMA %u.\n", pg.sb_major, pg.sb_minor, irq_sb, dma_sb, irq_card, dma_card);
  else if (is_gus)
    say("The GUS on the ISA8888 is at 240h for games now, IRQ %u, DMA %u.\n", irq_card, dma_card);
  else if (is_sb)
    say("The Sound Blaster (DSP %u.%02u) on the ISA8888 is at 220h for games now, IRQ %u, DMA %u%s, with AdLib at 388h.\n",
        pg.sb_major, pg.sb_minor, irq_card, dma_card, lo->st.dma16 ? " and 5" : "");
  else
    say("The PicoGUS on the ISA8888, in %s mode, is there for games now:\n", isa8888_pgus_mode_name(lo->st.mode));
  say_ports(&lo->st);
  if (!lo->st.qpi)
    say("Real-mode games will not find it: load JEMMEX and JLOAD QPIEMU.DLL first for those.\n");
  if (is_sb && !env_get("BLASTER"))
    say_blaster(lo->st.irq, lo->st.dma, pg.sb_major, lo->st.dma16);
  if (!is_gus || is_sb) {
    stay(low_lin);
    return 0;
  }
  if (wire.irq)
    say("The card's real interrupt is used: IRQ %u%s", wire.irq, lo->st.w_pirq && lo->st.w_was != wire.irq ? "" : ".\n");
  if (wire.irq && lo->st.w_pirq && lo->st.w_was != wire.irq)
    say(lo->st.w_was ? ", PCI line PIRQ%c, moved there from IRQ %u.\n" : ", PCI line PIRQ%c.\n", 'A' + lo->st.w_pirq - 1, lo->st.w_was);
  else if (!wire.irq && poll)
    say("The card's real interrupt is not used (/p): the clock asks the card.\n");
  else if (!wire.irq)
    say(lo->st.w_was ? "The card's real interrupt arrives on IRQ %u, where it can't be used: the clock asks the card.\n"
                     : "No real interrupt arrives from the card: the clock asks it instead.\n", lo->st.w_was);
  stay(low_lin);
  return 0;
}

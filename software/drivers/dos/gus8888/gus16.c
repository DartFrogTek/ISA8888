/* SPDX-License-Identifier: MIT */
/*
 * gus16.exe - the card on the ISA8888 for games with a 16-bit DOS extender.
 *
 *   hdpmi16i -r        the DPMI host for such programs, before this one
 *   gus8888            first: it has the card
 *   gus16              load it, stays in memory
 *
 * gus8888 lives in the 32-bit host, HDPMI32I, and a 16-bit program runs in
 * another one, where its ports are not caught.  This is a small program in that
 * host: it catches the same ports and passes each access on to gus8888, by the
 * real-mode address that QPIEMU calls for real-mode programs.  Interrupts need
 * nothing here: gus8888 calls the handler that real mode has, and the 16-bit
 * host has put its own there.
 *
 * A POPF does not change the interrupt flag in this host either (gus8888.c says
 * why), so those behind a PUSHF and CLI are replaced in the same way.
 *
 * Small model, and the C library only for its start-up: the rest runs in
 * protected mode behind gus16_pm.asm.
 */
#include <dos.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

#define P16_MAX 12u                     /* as in gus8888.c */
#define LOW_ID  0xD888u
#define RM_STK  384u                    /* bytes of real-mode stack for one access */
#define RM_NEST 6u

/* gus8888's struct low: where it says this program's part is, and its version */
#define P16_AT     18u
#define ST_OFF     24u
#define ST_VERSION 8u
#define ST_SIG     "G8LO"
typedef struct p16 {
  u32 call;
  u16 ports[P16_MAX][2];
  u8 n, on;
  u16 pad;
  u32 count, popfs;
} p16;

typedef struct frame {
  u16 gs, fs, es, ds;
  u32 edi, esi, ebp, esp0, ebx, edx, ecx, eax;
  union {
    struct { u16 ip, cs, fl; } cli;
    struct { u16 ret_ip, ret_cs, err, ip, cs, fl, sp, ss; } trap;
  } u;
} frame;

#pragma pack(push, 1)
typedef struct rm_regs {
  u32 edi, esi, ebp, zero, ebx, edx, ecx, eax;
  u16 flags, es, ds, fs, gs, ip, cs, sp, ss;
} rm_regs;
#pragma pack(pop)

typedef u8 __far *farp;

extern void trap_in(void), trap_out(void), cli_stub(void);
extern int enter_pm(void *entry, u16 host_seg);
extern void leave_pm(void *to, u16 code, u16 paras, u16 data);
extern u16 real_cs(void);
extern u16 code_dsel;
#pragma aux code_dsel "_*"
extern unsigned _STACKTOP;

static u16 g_ax, g_bx, g_cx, g_dx, g_si, g_di, g_cf;
extern void dpmi_(void);
#pragma aux dpmi_ = \
  "mov ax,g_ax" "mov bx,g_bx" "mov cx,g_cx" "mov dx,g_dx" "mov si,g_si" "mov di,g_di" \
  "int 31h" \
  "mov g_ax,ax" "mov g_bx,bx" "mov g_cx,cx" "mov g_dx,dx" "mov g_si,si" "mov g_di,di" \
  "sbb ax,ax" "mov g_cf,ax" \
  modify [ax bx cx dx si di];
extern int rm_call(rm_regs *r);         /* a far call in real mode; ES = DS */
#pragma aux rm_call = \
  "mov ax,301h" "xor bx,bx" "xor cx,cx" "int 31h" "sbb ax,ax" \
  parm [di] value [ax] modify [bx cx dx];
extern u16 sel_limit(u16 sel);          /* 0FFFFh for more */
#pragma aux sel_limit = \
  ".386" "movzx eax,ax" "lsl eax,eax" "jnz none" "cmp eax,0FFFFh" "jbe ok" "mov ax,0FFFFh" "jmp short ok" \
  "none: xor ax,ax" "ok:" parm [ax] value [ax];
extern int sel_is_32(u16 sel);
#pragma aux sel_is_32 = \
  ".386" "movzx eax,ax" "lar eax,eax" "shr eax,22" "and ax,1" parm [ax] value [ax];
extern u16 get_ds(void);
#pragma aux get_ds = "mov ax,ds" value [ax];
extern u16 get_cs(void);
#pragma aux get_cs = "mov ax,cs" value [ax];
extern void set_es_ds(void);
#pragma aux set_es_ds = "push ds" "pop es";
/* the host's entry for its own functions */
extern int vendor(const char *name, void *entry);
#pragma aux vendor = \
  "push es" "push cx" "xor di,di" "mov ax,168Ah" "int 2Fh" "pop bx" "mov [bx],di" "mov [bx+2],es" "pop es" "xor ah,ah" \
  parm [si] [cx] value [ax] modify [bx dx di];
static u32 api;
extern int api_trap(u16 first, u16 n, void *procs);
#pragma aux api_trap = \
  "mov ax,6" "call dword ptr api" "sbb ax,ax" parm [dx] [cx] [si] value [ax] modify [bx di];
extern void api_cli(u16 off, u16 sel);
#pragma aux api_cli = "mov ax,9" "xor bx,bx" "call dword ptr api" parm [dx] [cx] modify [ax bx si di];
extern void dos_text(const char *s);
#pragma aux dos_text = "mov ah,9" "int 21h" parm [dx] modify [ax];
extern void dos_exit(u8 code);
#pragma aux dos_exit = "mov ah,4Ch" "int 21h" parm [al] aborts;

static p16 __far *lnk;                  /* a selector, once in protected mode */
static u32 rm_to;
static u16 rm_ds;
static u8 rm_stack[RM_NEST][RM_STK];
static u8 rm_level;

/* ---- one access ---- */

static u16 pass(u16 port, u8 what, u16 v)
{
  rm_regs r;
  if (rm_level >= RM_NEST)
    return 0xFFFFu;
  memset(&r, 0, sizeof r);
  r.eax = v;
  r.ecx = what;                         /* bit 2 out, bit 3 word */
  r.edx = port;
  r.ip = (u16)rm_to;
  r.cs = (u16)(rm_to >> 16);
  r.ds = r.es = r.ss = rm_ds;
  r.sp = (u16)(rm_stack[rm_level++] + RM_STK);
  if (rm_call(&r))
    r.eax = 0xFFFFFFFFul;
  rm_level--;
  lnk->count++;
  return (u16)r.eax;
}

static u32 access(u16 port, u16 w, int out, u32 v)
{
  u8 what = (u8)(out ? 4 : 0);
  if (w == 1u)
    return pass(port, what, (u16)(v & 0xFFu)) & 0xFFu;
  what |= 8;
  if (w == 2u)
    return pass(port, what, (u16)v);
  v = pass(port, what, (u16)v) | ((u32)pass((u16)(port + 2u), what, (u16)(v >> 16)) << 16);
  return v;
}

/* the error code says what the instruction was (HX's HDPMIAPI.TXT) */
void pm_port(frame __far *f, int out)
{
  u16 e = f->u.trap.err, w = (e & 0x10u) ? ((e & 0x20u) ? 4u : 2u) : 1u, i;
  if (!(e & 8u)) {
    u16 port = (e & 0x40u) ? (u16)(e >> 8) : (u16)f->edx;
    u32 v = access(port, w, out, f->eax);
    if (!out)
      f->eax = w == 1u ? (f->eax & ~0xFFul) | v : w == 2u ? (f->eax & ~0xFFFFul) | v : v;
  } else {
    /* INS, OUTS, perhaps repeated.  In 16-bit segments, so the offsets are, too. */
    u32 n = !(e & 0x80u) ? 1ul : (e & 0x40u) ? f->ecx & 0xFFFFul : f->ecx, k = n;
    u16 ix = (u16)(out ? f->esi : f->edi), seg = f->es, step = (f->u.trap.fl & 0x400u) ? 0u - w : w;
    if (out)
      switch (e >> 8) {
      case 0x26: seg = f->es; break;
      case 0x2E: seg = f->u.trap.cs; break;
      case 0x36: seg = f->u.trap.ss; break;
      case 0x64: seg = f->fs; break;
      case 0x65: seg = f->gs; break;
      default:   seg = f->ds; break;
      }
    for (; k; --k, ix += step) {
      u32 v = 0;
      if (out) {
        for (i = 0; i < w; ++i)
          v |= (u32)*(farp)MK_FP(seg, ix + i) << (i * 8u);
        (void)access((u16)f->edx, w, 1, v);
      } else {
        v = access((u16)f->edx, w, 0, 0);
        for (i = 0; i < w; ++i)
          *(farp)MK_FP(seg, ix + i) = (u8)(v >> (i * 8u));
      }
    }
    if (out)
      f->esi = (f->esi & 0xFFFF0000ul) | ix;
    else
      f->edi = (f->edi & 0xFFFF0000ul) | ix;
    if (e & 0x80u)
      f->ecx -= n;
  }
  f->u.trap.ip += e & 7u;
}

/* ---- PUSHF, CLI ... POPF: gus8888.c, for 16-bit code ---- */

/* The length of the instruction at p; 0 = not one a compiler writes.
   *to = where a jump goes, relative to the next instruction, else 0. */
static u16 insn_len(farp p, int *to)
{
  farp s = p;
  u16 imm = 2, adr = 2, modrm = 0, n = 0, op;
  *to = 0;
  for (;; ++p) {
    if (*p == 0x66)
      imm = 4;
    else if (*p == 0x67)
      adr = 4;
    else if (!(*p == 0x26 || *p == 0x2E || *p == 0x36 || *p == 0x3E || *p == 0x64 || *p == 0x65 || *p == 0xF2 ||
               *p == 0xF3 || *p == 0xF0))
      break;
  }
  op = *p++;
  if (op == 0x0F) {
    op = *p++;
    if (op >= 0x80 && op <= 0x8F) {
      *to = *(int __far *)p;
      n = imm;
    } else if ((op >= 0x90 && op <= 0x9F) || op == 0xAF || op == 0xA3 || op == 0xA5 || op == 0xAB || op == 0xAD ||
               (op >= 0xB2 && op <= 0xB7) || (op >= 0xBB && op <= 0xBF) || op == 0xB3 || op <= 0x03) {
      modrm = 1;
    } else if (op == 0xA4 || op == 0xAC || op == 0xBA) {
      modrm = 1;
      n = 1;
    } else if (!(op == 0xA0 || op == 0xA1 || op == 0xA8 || op == 0xA9)) {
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
    n = op == 0x68 || op == 0x69 ? imm : op == 0x6A || op == 0x6B ? 1 : 0;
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
    n = adr;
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
    case 0xE8: n = imm; break;
    case 0xE9: *to = *(int __far *)p; n = imm; break;
    case 0xEC: case 0xED: case 0xEE: case 0xEF: break;
    case 0xF6: modrm = 1; n = (*p & 0x38u) < 0x10u ? 1 : 0; break;
    case 0xF7: modrm = 1; n = (*p & 0x38u) < 0x10u ? imm : 0; break;
    default:
      if (op < 0xF8 || op > 0xFD)
        return 0;
    }
  }
  if (modrm) {
    u16 m = *p++, mod = m >> 6, rm = m & 7u;
    if (mod == 3u) {
    } else if (adr == 2u) {
      p += mod == 0 ? (rm == 6u ? 2 : 0) : mod;
    } else {
      if (rm == 4u)
        rm = *p++ & 7u;
      p += mod == 0 ? (rm == 5u ? 4 : 0) : mod == 1u ? 1 : 4;
    }
  }
  return (u16)(FP_OFF(p) - FP_OFF(s)) + n;
}

/* The POPFs that are CLIs now, by linear address, with the code around each:
   another program may have a CLI of its own there later. */
#define POPS 256u
static struct pop { u32 at, before, after; u8 kind; } pops[POPS];

static u32 sel_base(u16 sel)
{
  g_ax = 6;
  g_bx = sel;
  dpmi_();
  return ((u32)g_cx << 16) | g_dx;
}
static u16 pop_hash(u32 at) { return (u16)((u16)at ^ (u16)(at >> 8)) & (POPS - 1u); }
static struct pop *pop_find(u32 at, farp p)
{
  u16 k = pop_hash(at), n;
  for (n = 0; n < 16u; ++n, k = (k + 1u) & (POPS - 1u))
    if (pops[k].at == at)
      return pops[k].before == *(u32 __far *)(p - 4) && pops[k].after == *(u32 __far *)(p + 1) ? &pops[k] : 0;
  return 0;
}

#define FOUND 16u
/* The POPFs from cs:ip to the end of the function. */
static void patch_popfs(u16 cs, u16 ip, u32 base)
{
  static u16 found[FOUND];
  static u8 kind[FOUND];
  u16 at = ip, far_to = ip, n_found = 0, k, n, i, limit = sel_limit(cs), rw;
  while (at - ip < 4096u && at < limit - 16u && at >= ip) {
    farp p = (farp)MK_FP(cs, at);
    int to;
    u16 op = *p;
    n = insn_len(p, &to);
    if (!n)
      break;
    if (op == 0x66 && p[1] == 0x9D)
      op = 0x9D;
    if (op == 0x9D && n_found < FOUND) {
      kind[n_found] = (u8)(*p == 0x66 ? 2 : 1);
      found[n_found++] = at;
    }
    at += n;
    if (to > 0 && to < 4096 && at + (u16)to > far_to)
      far_to = at + (u16)to;
    if ((op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCA || op == 0xCF || op == 0xE9 || op == 0xEB) && at > far_to)
      break;
  }
  if (!n_found)
    return;
  g_ax = 0x000A;                        /* the same memory to write to */
  g_bx = cs;
  dpmi_();
  if (g_cf)
    return;
  rw = g_ax;
  for (i = 0; i < n_found; ++i) {       /* the bytes first: they may be next to each other */
    farp p = (farp)MK_FP(rw, found[i]);
    p[0] = 0xFA;
    if (kind[i] == 2)
      p[1] = 0x90;
  }
  for (i = 0; i < n_found; ++i) {
    u32 lin = base + found[i];
    for (n = 0, k = pop_hash(lin); n < 16u; ++n, k = (k + 1u) & (POPS - 1u))
      if (!pops[k].at || pops[k].at == lin)
        break;
    if (n == 16u)
      k = pop_hash(lin);                /* full: an old one makes room */
    pops[k].at = lin;
    pops[k].kind = kind[i];
    lnk->popfs++;
  }
  /* an older one a few bytes away has a new neighbour */
  for (k = 0; k < POPS; ++k) {
    u32 off = pops[k].at - base;
    if (!pops[k].at || off < 4u || off >= limit - 5u)
      continue;
    for (i = 0; i < n_found; ++i)
      if ((u16)((u16)off - found[i] + 8u) <= 16u) {
        pops[k].before = *(u32 __far *)MK_FP(cs, (u16)off - 4u);
        pops[k].after = *(u32 __far *)MK_FP(cs, (u16)off + 1u);
        break;
      }
  }
  g_ax = 1;
  g_bx = rw;
  dpmi_();
}

/* 1 = this CLI stands for a POPF, 2 = for a POPFD */
int pm_cli(frame __far *f)
{
  u16 cs = f->u.cli.cs, ip = f->u.cli.ip, n;
  farp p;
  const struct pop *q;
  u32 base;
  if (ip < 16u || sel_is_32(cs))
    return 0;
  p = (farp)MK_FP(cs, ip - 1u);         /* the CLI */
  base = sel_base(cs);
  q = pop_find(base + ip - 1u, p);
  if (q)
    return q->kind;
  for (n = 0; n < 5u && p[-1] != 0x9C; ++n, --p) /* registers saved or the flags fetched in between */
    if (!((p[-1] >= 0x50 && p[-1] <= 0x5F) || p[-1] == 0x1E || p[-1] == 0x06))
      return 0;
  if (p[-1] == 0x9C)
    patch_popfs(cs, ip, base);
  return 0;
}

/* ---- loading ---- */

static void fail(const char *s)
{
  dos_text(s);
  dos_exit(1);
}

void main(void)
{
  static union REGS r;
  static struct SREGS s;
  static u16 procs[4], to[2];
  static u32 entry;
  u16 low_seg, low_off, code = real_cs(), paras, host = 0, i, off, alias;
  u8 __far *low;

  segread(&s);
  r.x.ax = LOW_ID;
  int86x(0x2F, &r, &r, &s);
  low_seg = s.es;
  low_off = r.x.di;
  low = (u8 __far *)MK_FP(low_seg, low_off);
  if (r.x.ax != 0x3847u || _fmemcmp(low, ST_SIG, 4))
    fail("gus16: load gus8888 first.\r\n$");
  if (*(u32 __far *)(low + ST_OFF) != ST_VERSION)
    fail("gus16: this gus8888 is from another build.\r\n$");
  off = *(u16 __far *)(low + P16_AT);
  low += off;
  lnk = (p16 __far *)low;
  if (lnk->on)
    fail("gus16 is loaded already.\r\n$");
  if (!lnk->call)
    fail("gus16: gus8888 was loaded without JEMMEX and QPIEMU, which this needs.\r\n$");
  rm_to = lnk->call;
  rm_ds = get_ds();

  /* everything up to the top of the stack stays; the environment does not */
  paras = (u16)(rm_ds - _psp + ((_STACKTOP + 15u) >> 4));

  segread(&s);
  r.x.ax = 0x1687;
  int86x(0x2F, &r, &r, &s);
  if (r.x.ax)
    fail("gus16: load HDPMI16I -r first.\r\n$");
  entry = ((u32)s.es << 16) | r.x.di;
  if (r.x.si) {
    /* memory for the host: DOS gave all of it to us, so it comes from behind our stack */
    host = _psp + paras;
    paras += r.x.si;
    if (host + r.x.si > *(u16 __far *)MK_FP(_psp, 2))
      fail("gus16: not enough memory.\r\n$");
  }
  r.h.ah = 0x4A;
  r.x.bx = paras;
  s.es = _psp;
  int86x(0x21, &r, &r, &s);
  if (enter_pm(&entry, host))
    fail("gus16: load HDPMI16I -r first.\r\n$");

  /* ---- 16-bit protected mode ---- */
  g_ax = 0x000A;                        /* our code segment, to write to */
  g_bx = get_cs();
  dpmi_();
  alias = g_ax;
  *(u16 __far *)MK_FP(alias, FP_OFF(&code_dsel)) = get_ds();
  g_ax = 2;                             /* gus8888's low memory */
  g_bx = low_seg;
  dpmi_();
  lnk = (p16 __far *)MK_FP(g_ax, FP_OFF(low));
  if (vendor("HDPMI", &api))
    fail("gus16: the DPMI host is not HDPMI16I. Load HDPMI16I -r first.\r\n$");
  procs[0] = FP_OFF(trap_in);
  procs[2] = FP_OFF(trap_out);
  procs[1] = procs[3] = get_cs();
  for (i = 0; i < lnk->n; ++i)
    if (api_trap(lnk->ports[i][0], lnk->ports[i][1], procs))
      fail("gus16: this HDPMI cannot catch ports. The file must be HDPMI16I.EXE, with the I.\r\n$");
  api_cli(FP_OFF(cli_stub), get_cs());
  lnk->on = 1;
  dos_text("Games with a 16-bit DOS extender will find the card too.\r\n$");
  g_ax = 0x306;                         /* SI:DI = the switch to real mode */
  dpmi_();
  to[0] = g_di;
  to[1] = g_si;
  leave_pm(to, code, paras, rm_ds);
}

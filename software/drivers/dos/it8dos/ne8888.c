/* SPDX-License-Identifier: MIT */
/*
 * ne8888 - packet driver for an NE2000 on the ISA8888, a resident program for
 * real-mode DOS.
 *
 *   it8dos setup      once per boot
 *   ne8888            the network card is at packet interrupt 60h from now on
 *   ne8888 int=61     ... at another one
 *   ne8888 /s         what it did so far
 *   ne8888 /u         take it out of memory again
 *
 * DOS network programs (mTCP, network games) talk to a card through a packet
 * driver: software interrupt 60h-80h, after FTP Software's Packet Driver
 * Specification 1.09.  The usual NE2000.COM wants the card's interrupt on the
 * ISA bus and does not know that other drivers share the bus.  This one does:
 * it8share.h says who may use the card when, together with gus8888 (a game's
 * sound) and fd8888 (the floppy).  In any order of loading.
 *
 * How a packet comes in:
 *   with gus8888       that has the card's interrupt line and the clock.  It looks
 *                      at the network card each time and calls net_entry;
 *   without, with the  the card's own interrupt, on whatever IRQ the PC has the
 *   interrupt board    PCI line;
 *   without            the clock chip's interrupt, 1024 times a second.
 * The timer interrupt (18 a second) looks too, for what all of them missed.
 *
 * The card work is core code: core/cards/isa8888_nic.c.  One port access of
 * 20 ms or more stops all card access until the PC is powered off.
 *
 * NE_QEMU: QEMU's own NE2000 (ne2k_pci) is the card (ne8888_qemu.c).
 */
#include "dos_it8888.h"

#include <stdlib.h>
#include <string.h>

/* What only the part that loads, shows and unloads needs: it does not stay (it8trans.h). */
#pragma code_seg("TRANS_TEXT", "TRANS")
#include "it8trans.h"
#include "../../../core/hw/it8888_cfg.c"
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#pragma code_seg()
#include "../../../core/cards/isa8888_ne2k.c"
#include "../../../core/cards/isa8888_nic.c"

#define NE_VERSION  0x0100u
#define NE_CALL     0xD8u             /* AH at the packet interrupt: calls of this program itself */
#define NE_HANDLES  8u
#define NE_TYPE     8u                /* bytes of a packet type */
#define NE_IFTYPE   54u               /* an NE2000, in the specification's list */
#define NE_SMALL    128u              /* a packet this short comes in while a track does */
#define NE_WITH_GUS 2u                /* packets in one call from gus8888: its interrupts are off */
#define NE_WAIT_US  5000ul
#define STK_IN      2560u             /* with the programs' receivers on it */
#define STK_CALL    1024u

typedef struct ne_stats {
  /* as the specification has them */
  u32 packets_in, packets_out, bytes_in, bytes_out, errors_in, errors_out, packets_lost;
  /* ours */
  u32 accesses, slow_us, max_us;
  u32 irqs, others, calls, late;      /* late: found by the timer interrupt */
  u32 unwanted, upload_waits, track_waits;
  u16 slow_port;
  u8 stopped, irq, poll, slot8;
  u8 mac[6];
} ne_stats;

typedef struct handle {
  u8 used, cls, n;
  u8 type[NE_TYPE];
  void (__far *receiver)();
} handle;

static ne_stats st;
static isa8888_nic nic;
static isa8888_backend be;
static handle hd[NE_HANDLES];
static u8 stk_in[STK_IN], stk_call[STK_CALL];
static u16 base;
static u8 chip;                       /* the card is in use */
static u8 calling, serving;
static u8 irq_is_on;                  /* the card may ask */
static u8 vec;
static void (__interrupt __far *old08)();
static void (__interrupt __far *old70)();
static void (__interrupt __far *old_irq)();
static void (__interrupt __far *old_vec)();

#ifdef NE_QEMU
#define IT8TSR_HW "ne8888_qemu.c"
#endif
#include "it8tsr.h"

#define BUS_LOOK (sh->net_port ? sh->net_port : (u16)(base + ISA8888_NIC_ISR))
#include "it8bus.h"

/* The card's status port is another register for a moment: nobody else looks. */
static unsigned lock_fl;
static int locked;
static void p_lock(void *c) { (void)c; locked = enter(&lock_fl) == 0; }
static void p_unlock(void *c) {
  (void)c;
  if (locked)
    irq_back(lock_fl);
  locked = 0;
}

static u8 status(void) {
  u8 v = 0;
  return p_r8(NULL, (u16)(base + ISA8888_NIC_ISR), &v) ? 0 : v;
}
static void ask_me(int on) {
  irq_is_on = (u8)on;
  (void)isa8888_nic_irq(&nic, on);
}

/* ---- a packet comes in ---- */

/* The program's receiver: AX = 0, BX = handle, CX = length; it answers with a
   buffer in ES:DI, 0:0 = not wanted.  Then again with AX = 1, DS:SI = the buffer. */
extern u32 call_ask(void (__far *fp)(), unsigned h, unsigned len);
#pragma aux call_ask = \
  ".386" \
  "push ds" \
  "push es" \
  "push fs" \
  "push gs" \
  "push bp" \
  "push dx" \
  "push ax" \
  "mov bp,sp" \
  "xor ax,ax" \
  "mov di,ax" \
  "mov es,ax" \
  "cld" \
  "call dword ptr [bp]" \
  "cld" \
  "mov cx,es" \
  "pop ax" \
  "pop ax" \
  "mov ax,di" \
  "mov dx,cx" \
  "pop bp" \
  "pop gs" \
  "pop fs" \
  "pop es" \
  "pop ds" \
  parm [dx ax] [bx] [cx] value [dx ax] modify [bx cx si di];
extern void call_give(void (__far *fp)(), unsigned h, unsigned len, void __far *b);
#pragma aux call_give = \
  ".386" \
  "push ds" \
  "push es" \
  "push fs" \
  "push gs" \
  "push bp" \
  "push dx" \
  "push ax" \
  "mov bp,sp" \
  "mov ax,es" \
  "mov ds,ax" \
  "mov ax,1" \
  "cld" \
  "call dword ptr [bp]" \
  "cld" \
  "pop ax" \
  "pop ax" \
  "pop bp" \
  "pop gs" \
  "pop fs" \
  "pop es" \
  "pop ds" \
  parm [dx ax] [bx] [cx] [es si] modify [ax bx cx dx si di];

static u8 head[14u + NE_TYPE];

static handle *whose(unsigned have) {
  int raw = head[12] < 6u;            /* up to 1535 it is a length: an 802.3 packet */
  unsigned at = raw ? 14u : 12u, i;
  for (i = 0; i < NE_HANDLES; ++i)
    if (hd[i].used && hd[i].cls == (raw ? 11u : 1u) && at + hd[i].n <= have && !memcmp(head + at, hd[i].type, hd[i].n))
      return &hd[i];
  return NULL;
}

static void __far work_in(void) {
  unsigned len, have, n = 0, most = sh->gus ? NE_WITH_GUS : 32u;
  u8 again = 0;
  u8 __far *to;
  handle *h;
  int rc;
  serving = 1;
  chip = 1;
  if (irq_is_on)
    ask_me(0);                        /* the line goes quiet */
  for (;;) {
    if (stopped)
      break;
    if (!turn_ok() || n >= most) {
      again = 1;
      break;
    }
    if ((rc = isa8888_nic_rx(&nic, &len)) <= 0)
      break;
    if (sh->turn == IT8SH_FDC && (len > NE_SMALL || n)) {
      again = 2;                      /* 20 us from access to access: a long one takes 15 ms or more */
      st.track_waits++;
      break;
    }
    ++n;
    have = len < sizeof head ? len : sizeof head;
    if (isa8888_nic_rx_read(&nic, 0, head, have))
      break;
    st.packets_in++;
    st.bytes_in += len;
    h = whose(have);
    to = NULL;
    if (h)
      to = (u8 __far *)call_ask(h->receiver, (unsigned)(h - hd) + 1u, len);
    else
      st.unwanted++;
    _disable();
    if (h && !to)
      st.packets_lost++;
    if (to && turn_ok()) {
      to = (u8 __far *)MK_FP((u16)(FP_SEG(to) + (FP_OFF(to) >> 4)), FP_OFF(to) & 15u);
      _fmemcpy(to, head, have);
      if (len > have && isa8888_nic_rx_read(&nic, have, to + have, len - have))
        break;
    }
    if (isa8888_nic_rx_done(&nic))
      break;
    if (to) {
      chip = 0;                       /* the program may send from there */
      call_give(h->receiver, (unsigned)(h - hd) + 1u, len, to);
      _disable();
      if (chip) {
        again = 1;
        break;
      }
      chip = 1;
    }
  }
  st.errors_in = nic.rx_errors;
  sh->net_wait = again;
  if (again != 2u && turn_ok())
    ask_me(1);
  else
    sh->net_wait = again ? again : 1u;
  chip = 0;
  serving = 0;
}

#define TOP(s) ((unsigned)FP_OFF(s) + (unsigned)sizeof(s))

/* The compiler takes SS = DS for granted in every other function: an interrupt
   program calls only this and on_stack. */
/* Interrupts are off.  The card has something, or had. */
static void net_event(void) {
  if (stopped || serving || !turn_ok())
    return;
  if (chip) {
    if (irq_is_on) {                  /* in the middle of a call: quiet, and it switches it on again */
      irq_is_on = 0;
      (void)status();
      (void)p_w8(NULL, (u16)(base + N_IMR), 0);
      (void)status();
    }
    return;
  }
  on_stack(work_in, TOP(stk_in));
}

/* from gus8888 */
static void __far __loadds net_entry(void) {
  st.calls++;
  net_event();
}

static int wants(void) { return (status() & ISA8888_NIC_WANTS) || sh->net_wait; }

static void __interrupt __far new_irq(void) {
  /* chip: between two accesses of a call, all with interrupts on, the status port is itself */
  if (!irq_is_on || stopped || !turn_ok() || !(status() & ISA8888_NIC_WANTS)) {
    st.others++;
    _chain_intr(old_irq);
  }
  st.irqs++;
  net_event();
  if (st.irq >= 8u) {
    outp(0xA0, 0x60u | (st.irq & 7u));
    outp(0x20, 0x62);
  } else {
    outp(0x20, 0x60u | st.irq);
  }
}

static u8 cmos_rd(u8 r) { outp(0x70, r); return (u8)inp(0x71); }
static void cmos_wr(u8 r, u8 v) { outp(0x70, r); outp(0x71, v); }
static void clock_on(void) {
  unsigned fl = irq_off();
  cmos_wr(0x8A, (u8)((cmos_rd(0x8A) & 0xF0u) | 6u));   /* 1024 a second */
  cmos_wr(0x8B, (u8)(cmos_rd(0x8B) | 0x40u));
  (void)cmos_rd(0x0C);
  outp(0xA1, inp(0xA1) & ~1u);
  outp(0x21, inp(0x21) & ~4u);
  irq_back(fl);
}

static void __interrupt __far new70(void) {
  if (*(volatile u8 IT8_FAR *)MK_FP(0x40, 0xA0) & 1u)
    _chain_intr(old70);               /* the BIOS waits with it */
  (void)cmos_rd(0x0C);
  if (!stopped && !serving && !chip && turn_ok() && wants()) {
    st.irqs++;
    net_event();
  }
  outp(0xA0, 0x60);
  outp(0x20, 0x62);
}

static void __interrupt __far new08(void) {
  (*old08)();
  _disable();
  if (stopped || serving || chip || !turn_ok())
    return;
  if (st.poll && !sh->gus && !(cmos_rd(0x0B) & 0x40u))
    clock_on();                       /* the BIOS switched it off after a wait */
  if (wants()) {
    st.late++;
    net_event();
  }
}

/* ---- the packet interrupt ---- */

static struct { u8 ah, al, dl, dh, ch, cl; u16 bx, cx, dx, si, di, ds, es; u8 cf, iflag; } r;

#define E_HANDLE  1u
#define E_CLASS   2u
#define E_TYPE    3u
#define E_NUMBER  4u
#define E_BADTYPE 5u
#define E_MCAST   6u
#define E_TERM    7u
#define E_MODE    8u
#define E_SPACE   9u
#define E_INUSE   10u
#define E_COMMAND 11u
#define E_SEND    12u
#define E_SET     13u
#define E_ADDRESS 14u
#define E_RESET   15u

static const char name[] = "ne8888";
static u8 my_mac[6];
static u8 mc_list[8 * 6];
static u8 mc_n;
static struct { u8 major, minor, length, addr_len; u16 mtu, multicast, rcv_bufs, xmt_bufs, int_num; } params =
  { 1, 9, 14, 6, ISA8888_NIC_MAX, sizeof mc_list, 3, 0, 0 };

static u8 access_type(void) {
  const u8 __far *t = (const u8 __far *)MK_FP(r.ds, r.si);
  unsigned i, n = r.cx, k = NE_HANDLES, m;
  if (r.al != 1u && r.al != 11u)
    return E_CLASS;
  if (r.bx != 0xFFFFu && r.bx != NE_IFTYPE)
    return E_TYPE;
  if (r.dl != 0)
    return E_NUMBER;
  if (n > NE_TYPE)
    return E_BADTYPE;
  for (i = 0; i < NE_HANDLES; ++i) {
    if (!hd[i].used) {
      if (k == NE_HANDLES)
        k = i;
      continue;
    }
    m = n < hd[i].n ? n : hd[i].n;
    if (hd[i].cls == r.al && !_fmemcmp(hd[i].type, t, m))
      return E_INUSE;
  }
  if (k == NE_HANDLES)
    return E_SPACE;
  _fmemcpy(hd[k].type, t, n);
  hd[k].n = (u8)n;
  hd[k].cls = r.al;
  hd[k].receiver = (void (__far *)())MK_FP(r.es, r.di);
  hd[k].used = 1;
  r.bx = k + 1u;                      /* new_vec moves it to AX */
  return 0;
}

/* A call with interrupts off comes from an interrupt, maybe from inside a tick
   of gus8888: an upload that runs may not end before this returns.  So a short
   wait here, and none later: nothing can start one with interrupts off. */
static int card_free(void) {
  u32 t0 = now32();
  int ok;
  while (!(ok = turn_ok()) && now32() - t0 < NE_WAIT_US) {
    _enable();
    _disable();
  }
  return ok;
}

static u8 chip_call(void) {
  int rc;
  switch (r.ah) {
  case 4: {
    const u8 __far *b = (const u8 __far *)MK_FP((u16)(r.ds + (r.si >> 4)), r.si & 15u);
    if (r.cx < 14u || r.cx > ISA8888_NIC_MAX)
      return E_SEND;
    rc = isa8888_nic_send(&nic, b, r.cx);
    st.errors_out = nic.tx_errors;
    if (rc)
      return E_SEND;
    st.packets_out++;
    st.bytes_out += r.cx;
    return 0;
  }
  case 7:
    return isa8888_nic_mode(&nic, nic.mode) ? E_RESET : 0u;
  case 20:
    if (r.cx < 1u || r.cx > 6u)
      return E_MODE;
    return isa8888_nic_mode(&nic, r.cx) ? E_MODE : 0u;
  case 22:
    if (r.cx % 6u)
      return E_ADDRESS;
    if (r.cx > sizeof mc_list)
      return E_SPACE;
    _fmemcpy(mc_list, MK_FP(r.es, r.di), r.cx);
    mc_n = (u8)(r.cx / 6u);
    return isa8888_nic_multicast(&nic, mc_list, mc_n) ? E_MCAST : 0u;
  case 25:
    if (r.cx != 6u)
      return E_ADDRESS;
    _fmemcpy(my_mac, MK_FP(r.es, r.di), 6);
    return isa8888_nic_address(&nic, my_mac) ? E_SET : 0u;
  }
  return E_COMMAND;
}

static void __far work_call(void) {
  u8 e = 0;
  handle *h = r.bx >= 1u && r.bx <= NE_HANDLES && hd[r.bx - 1u].used ? &hd[r.bx - 1u] : NULL;
  if (r.iflag)
    _enable();
  switch (r.ah) {
  case 2:
    _disable();
    e = access_type();
    break;
  case 3:
  case 5:
    if (!h)
      e = E_HANDLE;
    else
      h->used = 0;
    if (r.ah == 5u && !e)
      e = E_TERM;                     /* ne8888 /u does that */
    break;
  case 6:
    if (r.cx < 6u) {
      e = E_SPACE;
      break;
    }
    _fmemcpy(MK_FP(r.es, r.di), nic.mac, 6);
    r.cx = 6;
    break;
  case 7:
  case 20:
  case 25:
  case 22:
    if (!h && r.ah != 22u && r.ah != 25u) {
      e = E_HANDLE;
      break;
    }
  case 4:
    _disable();
    if (chip || stopped) {
      e = r.ah == 4u ? E_SEND : E_RESET;
      break;
    }
    chip = 1;
    if (r.iflag) {
      _enable();
    } else if (!card_free()) {
      chip = 0;
      e = r.ah == 4u ? E_SEND : E_RESET;
      break;
    }
    e = chip_call();
    _disable();
    if (!irq_is_on && sh->net_wait != 2u && turn_ok())
      ask_me(1);                      /* one came meanwhile */
    chip = 0;
    break;
  default:
    e = E_COMMAND;
    break;
  }
  _disable();
  r.cf = e != 0;
  if (e)
    r.dh = e;
}

/* The start of the interrupt program as the specification wants it: a jump,
   "PKT DRVR" at the fourth byte.  main() fills in the rest. */
static u8 entry[] = { 0xEB, 0x0A, 0x90, 'P', 'K', 'T', ' ', 'D', 'R', 'V', 'R', 0, 0xEA, 0, 0, 0, 0 };

static int left;
static void __far work_leave(void) {
  unsigned i;
  left = 0;
  if (*(const u8 IT8_FAR * IT8_FAR *)MK_FP(0, vec * 4u) != (const u8 IT8_FAR *)entry)
    return;
  for (i = 0; i < NE_HANDLES; ++i)
    if (hd[i].used)
      return;
  if (_dos_getvect(0x08) != (void (__interrupt __far *)())new08 ||
      (st.irq && _dos_getvect(st.irq < 8u ? 8u + st.irq : 0x68u + st.irq) != (void (__interrupt __far *)())new_irq) ||
      (st.poll && _dos_getvect(0x70) != (void (__interrupt __far *)())new70))
    return;
  chip = 1;
  (void)isa8888_nic_close(&nic);
  sh->net_entry = 0;
  {
    u16 mine = sh->net_port;
    sh->net_port = 0;
    if (sh->guard == mine)
      sh->guard = IT8SH_LOOK(it8_alias);
  }
  sh->net_wait = 0;
  _dos_setvect(0x08, old08);
  if (st.irq) {
    if (st.irq >= 8u)
      outp(0xA1, inp(0xA1) | (1u << (st.irq & 7u)));
    else
      outp(0x21, inp(0x21) | (1u << st.irq));
    _dos_setvect(st.irq < 8u ? 8u + st.irq : 0x68u + st.irq, old_irq);
  }
  if (st.poll) {
    if (!sh->gus)
      cmos_wr(0x0B, (u8)(cmos_rd(0x0B) & ~0x40u));
    _dos_setvect(0x70, old70);
  }
  _dos_setvect(vec, old_vec);
  left = 1;
}

static void __interrupt __far new_vec(union INTPACK p) {
  u8 op = p.h.ah;
  p.w.flags &= ~INTR_CF;
  if (op == 1u) {
    p.w.bx = 1;
    p.h.ch = 1;
    p.h.cl = 0;
    p.w.dx = NE_IFTYPE;
    p.h.al = 2;                       /* basic and extended functions */
    p.w.ds = FP_SEG(name);
    p.w.si = FP_OFF(name);
    return;
  }
  if (op == 10u) {
    p.w.es = FP_SEG(&params);
    p.w.di = FP_OFF(&params);
    return;
  }
  if (op == 21u) {
    p.w.ax = nic.mode;
    return;
  }
  if (op == 23u) {
    p.w.es = FP_SEG(mc_list);
    p.w.di = FP_OFF(mc_list);
    p.w.cx = mc_n * 6u;
    return;
  }
  if (op == 24u) {
    st.packets_lost += nic.overruns;
    nic.overruns = 0;
    p.w.ds = FP_SEG(&st);
    p.w.si = FP_OFF(&st);
    return;
  }
  if (op == NE_CALL && p.w.bx == 0x8888u) {
    if (p.h.al == 1u && !calling && !serving) {
      on_stack(work_leave, TOP(stk_call));
      p.w.bx = left;
    }
    p.w.es = FP_SEG(&st);
    p.w.di = FP_OFF(&st);
    p.w.cx = _psp;
    p.w.si = FP_OFF(stk_in);
    p.w.dx = FP_OFF(stk_call);
    return;
  }
  if (calling) {                      /* from an interrupt inside another call */
    p.w.flags |= INTR_CF;
    p.h.dh = E_SEND;
    return;
  }
  calling = 1;
  r.ah = op;
  r.al = p.h.al;
  r.bx = p.w.bx;
  r.cx = p.w.cx;
  r.dl = p.h.dl;
  r.dh = p.h.dh;
  r.si = p.w.si;
  r.di = p.w.di;
  r.ds = p.w.ds;
  r.es = p.w.es;
  r.iflag = (p.w.flags & INTR_IF) != 0;
  on_stack(work_call, TOP(stk_call));
  p.h.dh = r.dh;
  if (r.cf)
    p.w.flags |= INTR_CF;
  else if (op == 2u)
    p.w.ax = r.bx;
  else if (op == 6u)
    p.w.cx = r.cx;
  calling = 0;
}

/* ---- the program part ---- */
#pragma code_seg("TRANS_TEXT", "TRANS")

static int resident(u8 what, union REGS *o, struct SREGS *s) {
  union REGS i;
  unsigned v;
  for (v = 0x60; v <= 0x80u; ++v) {
    const u8 IT8_FAR *e = *(const u8 IT8_FAR * IT8_FAR *)MK_FP(0, v * 4u);
    if (!e || _fmemcmp(e + 3, entry + 3, 9))
      continue;
    memset(&i, 0, sizeof i);
    memset(s, 0, sizeof *s);
    i.h.ah = 1;
    i.h.al = 0xFF;
    int86x((int)v, &i, o, s);
    if (o->x.cflag || _fstrcmp((const char __far *)MK_FP(s->ds, o->x.si), name))
      continue;
    i.h.ah = NE_CALL;
    i.h.al = what;
    i.x.bx = 0x8888u;
    int86x((int)v, &i, o, s);
    vec = (u8)v;
    return 1;
  }
  return 0;
}

static unsigned untouched(u16 seg, u16 off, unsigned n) {
  const u8 IT8_FAR *k = (const u8 IT8_FAR *)MK_FP(seg, off);
  unsigned i = 0;
  while (i < n && k[i] == 0xA5)
    ++i;
  return i;
}

static void say_mac(const u8 IT8_FAR *m) {
  char b[4];
  unsigned i;
  for (i = 0; i < 6u; ++i) {
    b[0] = "0123456789ABCDEF"[m[i] >> 4];
    b[1] = "0123456789ABCDEF"[m[i] & 15u];
    b[2] = i < 5u ? ':' : 0;
    b[3] = 0;
    say(b);
  }
}

static int show(void) {
  union REGS o;
  struct SREGS s;
  const ne_stats *p;
  if (!resident(0, &o, &s)) {
    say("ne8888 is not loaded.\r\n");
    return 1;
  }
  p = (const ne_stats *)MK_FP(s.es, o.x.di);
  say_n("Packet driver at interrupt ", vec, 16);
  say("h, card address ");
  say_mac(p->mac);
  say(p->slot8 ? ", in an 8-bit slot" : "");
  say_n("\r\npackets received    ", p->packets_in, 10);
  say_n(" (", p->bytes_in, 10);
  say_n(" bytes), ", p->unwanted, 10);
  say(" of them for no program here");
  say_n("\r\npackets sent        ", p->packets_out, 10);
  say_n(" (", p->bytes_out, 10);
  say_n(" bytes)\r\nerrors              ", p->errors_in, 10);
  say_n(" received, ", p->errors_out, 10);
  say_n(" sent, ", p->packets_lost, 10);
  say_n(" lost\r\ncame by             ", p->irqs, 10);
  say(p->poll ? " looks of the clock" : " interrupts");
  say_n(", ", p->calls, 10);
  say_n(" calls of gus8888, ", p->late, 10);
  say_n(" timer ticks\r\ncard accesses       ", p->accesses, 10);
  say_n(", the slowest took ", p->max_us, 10);
  say_n(" us\r\nwaited              ", p->upload_waits, 10);
  say_n(" times for a sound upload, ", p->track_waits, 10);
  say_n(" times for a floppy track\r\nstack never used    ", untouched(s.es, o.x.si, STK_IN), 10);
  say_n(" and ", untouched(s.es, o.x.dx, STK_CALL), 10);
  if (p->stopped && p->slow_us) {
    say_n("\r\nSTOPPED: an access at ", p->slow_port, 16);
    say_n("h took ", p->slow_us, 10);
    say(" us. Power off at the wall for 30 seconds.");
  } else if (share_open() && sh->stopped) {
    say("\r\nSTOPPED: another driver had a slow access (gus8888 /s, fd8888 /s). Power off at the wall for 30 seconds.");
  }
  say("\r\n");
  return p->stopped || (sh && sh->stopped) ? 2 : 0;
}

static int unload(void) {
  union REGS o;
  struct SREGS s;
  if (!resident(1, &o, &s)) {
    say("ne8888 is not loaded.\r\n");
    return 1;
  }
  if (o.x.bx != 1u) {
    say("A program still uses it, or another resident program was loaded after ne8888: end that first.\r\n");
    return 1;
  }
  free_program(o.x.cx);
  say("ne8888 is out of memory.\r\n");
  return 0;
}

static u8 pic_rd(unsigned port, u8 what) { outp(port, what); return (u8)inp(port); }
static u16 requests(void) { return (u16)((pic_rd(0x20, 0x0A) | (u16)pic_rd(0xA0, 0x0A) << 8) & 0xDEF8u); }

/* The card asks for a moment: which IRQ comes up with it, and goes away again?
   The interrupt controller shows that without an interrupt.  0 = none. */
static u8 find_irq(void) {
  unsigned fl = irq_off(), i, k;
  u16 before = 0, up = 0xFFFF, after = 0;
  u32 t;
  for (k = 0; k < 2u; ++k) {
    for (t = now32(); now32() - t < 1000u;)
      before |= requests();
    if (isa8888_nic_raise(&nic))
      break;
    for (t = now32(); now32() - t < 100u;) {
    }
    for (t = now32(); now32() - t < 300u;)
      up &= requests();
    if (isa8888_nic_irq(&nic, 0))
      break;
    for (t = now32(); now32() - t < 100u;) {
    }
    after |= requests();
  }
  irq_back(fl);
  up &= (u16)~(before | after);
  if (stopped)
    return 0;
  for (i = 3; i < 16u; ++i)
    if (up & (1u << i))
      return (u8)i;
  return 0;
}

static int old_driver(void) {
  union REGS q;
  struct SREGS s;
  memset(&q, 0, sizeof q);
  memset(&s, 0, sizeof s);
  q.x.ax = 0xD800;
  int86x(0x13, &q, &q, &s);
  return old_gus8888() || (q.x.ax == 0x8888u && q.x.bx < 0x0200u);
}

int main(void) {
  char **argv = trans_argv;
  int argc;
  union REGS o;
  struct SREGS s;
  isa8888_ne2k found;
  const char IT8_FAR *a;
  int i, polled = 0;

  trans_keep((unsigned)FP_SEG((void __far *)main));
  argc = trans_args();
  a = trans_env("IT8ALIAS");
  if (a && *a)
    it8_alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  vec = 0x60;
  for (i = 1; i < argc; ++i) {
    if (!stricmp(argv[i], "/u"))
      return unload();
    if (!stricmp(argv[i], "/s"))
      return show();
    if (!stricmp(argv[i], "/p")) {
      polled = 1;
      continue;
    }
    if (!strnicmp(argv[i], "int=", 4)) {
      unsigned v = (unsigned)strtoul(argv[i] + 4, NULL, 16);
      if (v >= 0x60u && v <= 0x80u && v != 0x67u && v != 0x70u) {
        vec = (u8)v;
        continue;
      }
    }
    say("ne8888: packet driver for an NE2000 on the ISA8888\r\n"
        "  it8dos setup   first, once after the PC was switched on\r\n"
        "  ne8888         load it, at packet interrupt 60h\r\n"
        "  ne8888 int=61  load it at another one (60 to 80)\r\n"
        "  ne8888 /p      load it, and do not use the card's real interrupt\r\n"
        "  ne8888 /s      what it did so far\r\n"
        "  ne8888 /u      take it out of memory\r\n");
    return strcmp(argv[i], "/?") ? 1 : 0;
  }
  {
    u8 want = vec;
    if (resident(0, &o, &s)) {
      say("ne8888 is loaded already.\r\n");
      return 0;
    }
    vec = want;
    old_vec = _dos_getvect(vec);
    if (old_vec && !_fmemcmp((const u8 __far *)old_vec + 3, entry + 3, 9)) {
      say_n("Another packet driver is at interrupt ", vec, 16);
      say("h.\r\n");
      return 1;
    }
  }
  if (old_driver()) {
    say("This gus8888 or fd8888 is an old one that does not share the card. Use all from the same build.\r\n");
    return 1;
  }
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\r\n");
    return 1;
  }
#ifdef NE_QEMU
  ne_qemu();
#else
  if (!find_it8888())
    return 1;
#endif
  if (pg8888_here())
    return 1;
  if (!share_open()) {
    say("Not enough memory, or drivers of different versions. Use all from the same build.\r\n");
    return 1;
  }
  if (sh->stopped) {
    say("The card took too long to answer before. Power off at the wall for 30 seconds.\r\n");
    return 1;
  }

  memset(&be, 0, sizeof be);
  be.port_read = p_r8;
  be.port_write = p_w8;
  be.port_read16 = p_r16;
  be.port_write16 = p_w16;
  be.now_us = p_now;
  base = (u16)(it8_alias + 0x300u);
  if (isa8888_ne2k_probe(&be, base, &found) != 0) {
    say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\r\n"
                : "No NE2000 answers at 300h.\r\n");
    return 1;
  }
#ifdef NE_QEMU
  found.slot8 = NE_QEMU == 8;
#endif
  nic.lock = p_lock;
  nic.unlock = p_unlock;
  if (isa8888_nic_open(&nic, &be, base, &found, ISA8888_NIC_BCAST) != 0) {
    say("The card took too long to answer. Power off at the wall for 30 seconds.\r\n");
    return 1;
  }
  st.slot8 = nic.slot8;
  memcpy(st.mac, nic.mac, 6);
  if (!sh->gus) {
    st.irq = polled ? 0 : find_irq();
    st.poll = st.irq == 0;
  }
  if (stopped) {
    say("The card took too long to answer. Power off at the wall for 30 seconds.\r\n");
    return 1;
  }

  memset(stk_in, 0xA5, sizeof stk_in);
  memset(stk_call, 0xA5, sizeof stk_call);
  *(u32 *)(entry + 13) = (u32)(void __far *)new_vec;
  sh->net_port = (u16)(base + ISA8888_NIC_ISR);
  sh->net_bits = ISA8888_NIC_WANTS;
  if (!sh->guard)
    sh->guard = sh->net_port;
  _dos_setvect(vec, (void (__interrupt __far *)())MK_FP(FP_SEG(entry), FP_OFF(entry)));
  old08 = _dos_getvect(0x08);
  _dos_setvect(0x08, new08);
  if (st.irq) {
    unsigned v = st.irq < 8u ? 8u + st.irq : 0x68u + st.irq;
    old_irq = _dos_getvect(v);
    _dos_setvect(v, new_irq);
  }
  if (st.poll) {
    old70 = _dos_getvect(0x70);
    _dos_setvect(0x70, new70);
    clock_on();
  }
  _disable();
  ask_me(1);
  if (st.irq >= 8u) {
    outp(0xA1, inp(0xA1) & ~(1u << (st.irq & 7u)));
    outp(0x21, inp(0x21) & ~4u);
  } else if (st.irq) {
    outp(0x21, inp(0x21) & ~(1u << st.irq));
  }
  sh->net_entry = (u32)(void __far *)net_entry;
  _enable();

  _dos_freemem(*(u16 IT8_FAR *)MK_FP(_psp, 0x2C));
  *(u16 IT8_FAR *)MK_FP(_psp, 0x2C) = 0;
  {
    u16 paras = (u16)(FP_SEG(&st) + ((_STACKLOW + 15u) >> 4) - _psp);
    say_n("The NE2000 on the ISA8888 is at packet interrupt ", vec, 16);
    say("h now, card address ");
    say_mac(st.mac);
    say(".\r\n");
    if (sh->gus)
      say("gus8888 is loaded: it tells when a packet comes.");
    else if (st.irq)
      say_n("The card's real interrupt is used: IRQ ", st.irq, 10);
    else
      say("The card's interrupt is not used: the clock looks 1024 times a second.");
    say_n("\r\nne8888 uses ", paras / 64u + 1u, 10);
    say(" KB; ne8888 /u takes it out.\r\n");
    _dos_keep(0, paras);
  }
  return 0;
}

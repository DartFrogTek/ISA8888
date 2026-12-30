/*
 * fd8888 - the floppy drive on the ISA8888 as drive A:, a resident program
 * for real-mode DOS.
 *
 *   it8dos setup      once per boot
 *   fd8888            A: is the real drive from now on
 *   fd8888 /s         what it did so far
 *   fd8888 /u         take it out of memory again
 *
 * DOS reads and writes a disk drive through the BIOS call INT 13h.  A PC with
 * no floppy controller has nothing behind drive 0 there; this program answers
 * for drive 0 and leaves every other drive to the BIOS.  The timer interrupt
 * INT 08h is used for one thing: the motor goes off 2 seconds after the last
 * use.
 *
 * The card work is core code, the same as on Windows and in `it8dos test`:
 * core/hw/service_hw.c on this file's port I/O, and
 * core/cards/isa8888_floppy.c.  Nothing here calls DOS once it is resident.
 *
 * With gus8888 in memory too, a game's music plays on while a track comes in:
 * it8share.h says who may use the card when.  In either order of loading.
 *
 * One port or config access of 20 ms or more stops all card access until the
 * PC is powered off (behind an ASM1083 the next one would freeze the PC).
 *
 * FD_SIM (build_watcom.bat sim): dist\fd8888s.exe, a simulated card, with a disk
 * image as the disk (fd8888_sim.c).
 * FD_QEMU: QEMU's own floppy controller is the card (fd8888_qemu.c).
 */
#include "dos_it8888.h"

#include <stdlib.h>
#include <string.h>

/* one static drive instead of the C heap */
#define ISA8888_FLOPPY_SMALL
#define ISA8888_FLOPPY_MAX_SPT 15u
static void *drive_mem(unsigned n);
#define ISA8888_FLOPPY_ALLOC(n) drive_mem(n)
#define ISA8888_FLOPPY_FREE(p) ((void)(p))

/* What only the part that loads, shows and unloads needs: it does not stay (it8trans.h). */
#pragma code_seg("TRANS_TEXT", "TRANS")
#include "it8trans.h"
#ifndef FD_SIM   /* there it comes with dos_pci.c */
#include "../../../core/hw/it8888_cfg.c"
#endif
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#pragma code_seg()
#include "../../../core/hw/ddma.c"
#include "../../../core/hw/service_hw.c"
#include "../../../core/fdc/fdc.c"
#include "../../../core/cards/isa8888_floppy.c"

#define FD_VERSION    0x0200u      /* 2.0: shares the card (it8share.h) */
#define FD_ID         0x8888u
#define FD_CALL       0xD8u        /* INT 13h AH, DL = 0: the calls of this program itself */
#define FD_SLOW_US    20000ul      /* one bus access this slow: stop for good */
#define FD_MOTOR_MS   2000u        /* as the BIOS; also DOS's "same disk" time */
#define FD_NODISK_TICKS 40u        /* after "no disk", say so again without a new look: 2 s */
#define FD_DMA_BYTES  (15u * 512u)
#define FD_STACK      4096u

#define BDA_EQUIP   ((volatile u16 IT8_FAR *)MK_FP(0x40, 0x10))
#define BDA_FDSTAT  ((volatile u8 IT8_FAR *)MK_FP(0x40, 0x41))

typedef struct fd_stats {
  u32 calls, sectors_read, sectors_written, tracks_formatted, errors;
  u8 last_fn, last_err;      /* the last call that failed */
  u8 stopped;
  u16 slow_port;             /* the access that stopped it (config: 0-FFh) */
  u32 slow_us, max_us;
  u32 accesses;
} fd_stats;

static isa8888_floppy drive;
static isa8888_svc svc;
static isa8888_backend be;
static isa8888_floppy *f;
static fd_stats st;
static u8 stk[FD_STACK];
static u8 IT8_FAR *dma;
static u32 dma_phys;
static volatile int busy;
static int told;
static u8 last_status;
static int nodisk;
static u32 nodisk_t;
static u16 old_equip;
static u16 idle;
static void (__interrupt __far *old13)();
static void (__interrupt __far *old08)();

static void *drive_mem(unsigned n) {
  memset(&drive, 0, sizeof drive);
  return n <= sizeof drive ? &drive : NULL;
}

#ifdef FD_SIM
static u32 now32(void);
u32 it8_clock_us(void) { return now32(); }
#define IT8TSR_HW "dos_it8888.h"     /* its simulated card: dos_sim.c */
#define hw_in8 it8_in8
#define hw_out8 it8_out8
#define hw_in32 it8_in32
#define hw_out16 it8_out16
#define hw_out32 it8_out32
#elif defined(FD_QEMU)
#define IT8TSR_HW "fd8888_qemu.c"
#endif
#define IT8SH_TOUCH
#include "it8tsr.h"

/* ---- the platform: every access timed with interrupts off, so an interrupt
   program's time never counts as a slow bus ---- */

static int holding;                   /* interrupts are off from the arm to the end of the command */
static unsigned hold_fl;
static u32 hold_t;

static void hold_end(void) {
  if (holding) {
    holding = 0;
    irq_back(hold_fl);
  }
}

static void took(u32 t0, u16 where, u8 wr) {
  u32 us = now32() - t0;
  it8sh_touch((u8)(IT8SH_LAST_FDC | wr));
  st.accesses++;
  if (us > st.max_us)
    st.max_us = us;
  if (us >= FD_SLOW_US && !stopped) {
    stopped = 1;
    st.stopped = 1;
    st.slow_us = us;
    st.slow_port = where;
    sh->stopped = 1;
  }
}

/* May this access go out?  Interrupts are off. */
static int may(void) {
  if (sh->stopped)
    stopped = 1;
  return !stopped;
}

static int p_r8(void *c, uint16_t port, uint8_t *v) {
  unsigned fl;
  u32 t;
  (void)c;
  fl = irq_off();
  if (!may()) {
    irq_back(fl);
    return -1;
  }
  t = now32();
  *v = hw_in8(port);
  took(t, port, 0);
  irq_back(fl);
  return stopped ? -1 : 0;
}

static int p_w8(void *c, uint16_t port, uint8_t v) {
  unsigned fl;
  u32 t;
  (void)c;
  fl = irq_off();
  if (!may()) {
    irq_back(fl);
    return -1;
  }
  t = now32();
  hw_out8(port, v);
  took(t, port, 1);
  irq_back(fl);
  return stopped ? -1 : 0;
}

static int p_cfr(void *c, uint8_t off, uint8_t w, uint32_t *v) {
  unsigned fl;
  u32 t;
  (void)c;
  fl = irq_off();
  if (!may()) {
    irq_back(fl);
    return -1;
  }
  t = now32();
  *v = cfg_rd32(bus, dev, fn, off) >> ((off & 3u) * 8u);
  took(t, off, 0);
  irq_back(fl);
  if (w < 4)
    *v &= w == 2 ? 0xFFFFul : 0xFFul;
  return stopped ? -1 : 0;
}

static int p_cfw(void *c, uint8_t off, uint8_t w, uint32_t v) {
  unsigned fl;
  u32 t, keep;
  (void)c;
  fl = irq_off();
  if (!may()) {
    irq_back(fl);
    return -1;
  }
  t = now32();
  keep = hw_in32(0xCF8);
  hw_out32(0xCF8, cfg_addr(bus, dev, fn, off));
  if (w == 1)
    hw_out8((u16)(0xCFCu + (off & 3u)), (u8)v);
  else if (w == 2)
    hw_out16((u16)(0xCFCu + (off & 2u)), (u16)v);
  else
    hw_out32(0xCFC, v);
  hw_out32(0xCF8, keep);
  took(t, off, 1);
  irq_back(fl);
  return stopped ? -1 : 0;
}

static uint32_t p_ticks(void *c) { (void)c; return now32(); }

static int p_dmaw(void *c, uint32_t off, const uint8_t *data, uint32_t n) {
  (void)c;
  _fmemcpy(dma + (unsigned)off, data, (size_t)n);
  return 0;
}
static int p_dmar(void *c, uint32_t off, uint8_t *data, uint32_t n) {
  (void)c;
  _fmemcpy(data, dma + (unsigned)off, (size_t)n);
  return 0;
}

/* ---- turns: this side of core/cards/isa8888_share.c ---- */

static isa8888_backend raw;           /* the service without them */

/* Waits, with interrupts on, until no upload runs; for an arm also until one
   that waited has had its turn, and until a Sound Blaster pauses.  0 = go on, interrupts are off then and *fl has
   them as they were; -1 = no access any more. */
static int enter(int arm, unsigned *fl) {
  u32 t0 = now32();
  int waited = 0;
  if (holding && now32() - hold_t > IT8SH_HOLD_US)
    hold_end();                       /* the controller does not take its command */
  for (;;) {
    *fl = irq_off();
    if (!may())
      break;
    if ((sh->turn == IT8SH_NONE || sh->turn == IT8SH_FDC || (!arm && (sh->turn & IT8SH_LONG))) &&
        !(arm && sh->next && tsc_low() - sh->kept_tsc < sh->keep)) {
      sh->wants = 0;
      if (arm)
        sh->next = 0;
      sh->fdc_waits += (u32)waited;
      return 0;
    }
    sh->wants = 1;
    waited = 1;
    if (now32() - t0 > IT8SH_WAIT_US) {
      sh->wants = 0;
      if (!(sh->turn & IT8SH_LONG))
        stopped = 1;                  /* that upload never ends: who knows what the card does */
      break;
    }
    irq_back(*fl);
    _enable();
  }
  irq_back(*fl);
  return -1;
}

static int t_rd(void *c, uint16_t port, uint8_t *v) {
  unsigned fl;
  int rc;
  if (enter(0, &fl))
    return -1;
  if (sh->turn & IT8SH_LONG)
    it8sh_pace();
  rc = raw.port_read(c, port, v);
  irq_back(fl);
  return rc;
}
static int t_wr(void *c, uint16_t port, uint8_t v) {
  unsigned fl;
  int rc;
  if (enter(0, &fl))
    return -1;
  if (sh->turn & IT8SH_LONG)
    it8sh_pace();
  rc = raw.port_write(c, port, v);
  if (rc == 0 && (sh->turn & IT8SH_LONG)) {
    uint8_t s;                        /* a read behind each write */
    rc = raw.port_read(c, sh->guard, &s);
  }
  irq_back(fl);
  return rc;
}

/* The access before an arm or a finish is a read of this controller. */
static int guard_read(void) {
  uint8_t v;
  if (sh->last == IT8SH_LAST_FDC)
    return 0;
  sh->guard_reads++;
  it8sh_pace();
  return raw.port_read(raw.ctx, sh->guard, &v);
}

static int t_arm(int to_isa, unsigned ch, uint32_t off, uint32_t n, uint64_t deadline) {
  unsigned fl;
  int rc;
  if (enter(1, &fl))
    return -1;
  rc = guard_read();
  if (rc == 0)
    rc = (to_isa ? raw.ddma_arm_write : raw.ddma_arm_read)(raw.ctx, ch, off, n, deadline);
  if (rc) {
    irq_back(fl);
    return -1;
  }
  sh->turn = IT8SH_FDC;
  sh->fdc_turns++;
  hold_fl = fl;
  hold_t = now32();
  holding = 1;
  return 0;
}
static int t_arm_rd(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl) { (void)c; return t_arm(0, ch, off, n, dl); }
static int t_arm_wr(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl) { (void)c; return t_arm(1, ch, off, n, dl); }

static int t_finish(void *c, int *gone) {
  unsigned fl;
  int rc;
  hold_end();
  fl = irq_off();
  rc = guard_read();
  if (rc == 0)
    rc = raw.ddma_finish(c, gone);
  sh->turn = IT8SH_NONE;
  sh->kept_tsc = tsc_low();
  irq_back(fl);
  return rc;
}

/* The first wait after the arm: the controller has its command. */
static void t_sleep(void *c, uint32_t ms) {
  hold_end();
  raw.sleep_ms(c, ms);
}

static void turns_on(void) {
  isa8888_svc_backend(&svc, &raw);
  be = raw;
  be.port_read = t_rd;
  be.port_write = t_wr;
  be.ddma_arm_read = t_arm_rd;
  be.ddma_arm_write = t_arm_wr;
  be.ddma_finish = t_finish;
  be.sleep_ms = t_sleep;
}

/* ---- the BIOS disk calls, on the resident stack ---- */

static struct { u8 ah, al, ch, cl, dh; u16 es, bx, di; int cf; } r;

/* the drive's parameter table, as INT 1Eh points to one */
static const u8 dpt360[11] = { 0xDF, 0x02, 0x25, 0x02, 9, 0x2A, 0xFF, 0x50, 0xF6, 0x0F, 0x08 };
static const u8 dpt1200[11] = { 0xDF, 0x02, 0x25, 0x02, 15, 0x1B, 0xFF, 0x54, 0xF6, 0x0F, 0x08 };

static u8 bios_code(int rc) {
  if (stopped)
    return 0x20;
  switch (rc) {
  case ISA8888_FLOPPY_OK:        return 0x00;
  case ISA8888_FLOPPY_BAD_DATA:  return 0x10;
  case ISA8888_FLOPPY_NOT_FOUND: return 0x04;
  case ISA8888_FLOPPY_PROTECTED: return 0x03;
  case ISA8888_FLOPPY_BAD_ARG:   return 0x04;
  case ISA8888_FLOPPY_STOPPED:   return 0x20;
  }
  return 0x40;   /* the seek or the controller failed */
}

/* Is a disk in the drive?  With the motor on nothing is asked. */
static u8 disk_there(void) {
  int rc;
  if (stopped)
    return 0x20;
  if (nodisk && *BDA_TICKS - nodisk_t < FD_NODISK_TICKS)
    return 0x80;
  nodisk = 0;
  rc = isa8888_floppy_check_disk(f);
  if (rc == ISA8888_FLOPPY_FAILED && !stopped) {
    nodisk = 1;
    nodisk_t = *BDA_TICKS;
    return 0x80;
  }
  return bios_code(rc);
}

static u8 *far_ptr(u16 seg, u16 off) { return (u8 *)MK_FP((u16)(seg + (off >> 4)), off & 15u); }

static u8 scratch[512];

/* What kind of disk is it?  The boot sector at each data rate, then its own
   word on the layout. */
static void identify(void) {
  isa8888_floppy_flush(f);
  if (isa8888_floppy_read(f, 0, scratch) == ISA8888_FLOPPY_OK)
    isa8888_floppy_adopt_bpb(f, scratch);
}

/* READ (02h), WRITE (03h), VERIFY (04h).  r.al = sectors done. */
static u8 transfer(u8 op) {
  unsigned n = r.al, done = 0, cyl = r.ch | (unsigned)(r.cl & 0xC0u) << 2, sec = r.cl & 0x3Fu, head = r.dh, k;
  u8 *p = far_ptr(r.es, r.bx), e;
  const isa8888_fdc_geometry *g;
  int rc, again = 0;
  r.al = 0;
  if (n == 0 || n > 128u || sec == 0 || head > 1u)
    return 0x01;
  if ((e = disk_there()) != 0)
    return e;
  if (drive.autogeom && (cyl || head || sec != 1u))   /* DOS 6 reads the FAT first */
    identify();
  while (done < n) {
    g = isa8888_floppy_geometry(f);
    if (sec > g->sectors_per_track && done && head == 0) {   /* on to the other side, as the BIOS */
      head = 1;
      sec = 1;
    }
    if (sec > g->sectors_per_track || cyl >= g->cylinders)
      return 0x04;
    if (op == 3) {
      k = g->sectors_per_track - sec + 1u;
      if (k > n - done)
        k = n - done;
      rc = isa8888_floppy_write_sectors(f, cyl, head, sec, k, p);
      if (rc == ISA8888_FLOPPY_OK) {
        st.sectors_written += k;
        if (cyl == 0 && head == 0 && sec == 1)
          isa8888_floppy_adopt_bpb(f, p);
      }
    } else {
      u8 *to = op == 2 ? p : scratch;
      u32 lba = isa8888_fdc_chs_to_lba(g, cyl, head, sec);
      k = 1;
      rc = isa8888_floppy_read(f, lba, to);
      if (rc == ISA8888_FLOPPY_NOT_FOUND && !again) {   /* another kind of disk went in? */
        again = 1;
        identify();
        if (isa8888_floppy_geometry(f) != g)
          continue;
      }
      if (rc == ISA8888_FLOPPY_OK && lba == 0)
        isa8888_floppy_adopt_bpb(f, to);
      if (rc == ISA8888_FLOPPY_OK)
        st.sectors_read++;
    }
    if (rc != ISA8888_FLOPPY_OK)
      return bios_code(rc);
    done += k;
    sec += k;
    r.al = (u8)done;
    p = far_ptr(FP_SEG(p), (u16)(FP_OFF(p) + k * 512u));
  }
  return 0;
}

/* FORMAT TRACK (05h): ES:BX = C H R N for each sector */
static u8 format_track(void) {
  const u8 *id = far_ptr(r.es, r.bx);
  unsigned n = r.al, i, spt = isa8888_floppy_geometry(f)->sectors_per_track;
  u8 e;
  if (n != spt)   /* no 17h/18h call named the disk: the count does */
    if ((n != 9u && n != 15u && n != 8u) || !isa8888_floppy_set_layout(f, n == 15u ? "1200k" : n == 8u ? "320k" : "360k"))
      return 0x01;
  if (r.dh > 1u || r.ch >= isa8888_floppy_geometry(f)->cylinders)
    return 0x04;
  for (i = 0; i < n; ++i)
    if (id[i * 4u] != r.ch || id[i * 4u + 1u] != r.dh || id[i * 4u + 2u] == 0 || id[i * 4u + 2u] > n || id[i * 4u + 3u] != 2u)
      return 0x01;   /* not an ordinary DOS track */
  if ((e = disk_there()) != 0)
    return e;
  e = bios_code(isa8888_floppy_format_track(f, r.ch, r.dh));
  if (e == 0)
    st.tracks_formatted++;
  return e;
}

/* teletype output through the video BIOS: DOS cannot be called from here */
extern void tty(char ch);
#pragma aux tty = "mov ah,0Eh" "mov bx,7" "push bp" "int 10h" "pop bp" parm [al] modify [ax bx];

static void tell_stopped(void) {
  static const char m[] = "\r\nfd8888: the card took too long to answer, so drive A: is off.\r\n"
                          "Finish on the other drives, then power off at the wall for 30 seconds.\r\n";
  const char *p;
  if (!stopped || told)
    return;
  told = 1;
  for (p = m; *p; ++p)
    tty(*p);
}

static void __far work13(void) {
  u8 op = r.ah, e = 0;
  _enable();
  st.calls++;
  r.cf = 0;
  switch (op) {
  case 0x00:
    e = stopped ? 0x20 : 0;
    break;
  case 0x01:
    r.ah = last_status;
    r.cf = last_status != 0;
    return;
  case 0x02:
  case 0x03:
  case 0x04:
    e = transfer(op);
    break;
  case 0x05:
    e = format_track();
    break;
  case 0x08:            /* a 1.2 MB drive */
    r.al = 0;
    r.bx = 2;
    r.ch = 79;
    r.cl = 15;
    r.dh = 1;
    r.es = FP_SEG(dpt1200);
    r.di = FP_OFF(dpt1200);
    break;
  case 0x15:            /* a floppy drive that cannot tell when its door was open */
    r.ah = 1;
    return;
  case 0x16:
    e = 0x06;
    break;
  case 0x17:            /* the disk to format: 1, 2 = 360K, 3 = 1.2 MB */
    if (r.al < 1u || r.al > 3u)
      e = 0x01;
    else
      isa8888_floppy_set_layout(f, r.al == 3u ? "1200k" : "360k");
    break;
  case 0x18:
    if (r.ch == 39u && (r.cl & 0x3Fu) == 9u) {
      isa8888_floppy_set_layout(f, "360k");
      r.es = FP_SEG(dpt360);
      r.di = FP_OFF(dpt360);
    } else if (r.ch == 79u && (r.cl & 0x3Fu) == 15u) {
      isa8888_floppy_set_layout(f, "1200k");
      r.es = FP_SEG(dpt1200);
      r.di = FP_OFF(dpt1200);
    } else {
      e = 0x0C;
    }
    break;
  default:
    e = 0x01;
    break;
  }
  hold_end();
  if (stopped && sh->turn == IT8SH_FDC)
    sh->turn = IT8SH_NONE;            /* the end of the track never came */
  if (e) {
    st.errors++;
    st.last_fn = op;
    st.last_err = e;
  }
  last_status = e;
  *BDA_FDSTAT = e;
  r.ah = e;
  r.cf = e != 0;
  tell_stopped();
}

/* The motor, and the service's 32-bit clock, which must be read now and then. */
static void __far work08(void) {
  isa8888_floppy_poll(f);
  (void)be.now_us(be.ctx);
}

#define STACK_TOP ((unsigned)FP_OFF(stk) + FD_STACK)

static void __interrupt __far new13(union INTPACK p);

/* An interrupt program runs on the stack of whatever it interrupted, and the
   compiler takes SS = DS for granted in every other function: from here only
   on_stack may be called. */
static void __interrupt __far new08(void) {
  (*old08)();
  if (busy || stopped || (sh->turn != IT8SH_NONE && !(sh->turn & IT8SH_LONG)) || (!drive.motor && ++idle < 1024u))
    return;
  idle = 0;
  busy = 1;
  on_stack(work08, STACK_TOP);
  busy = 0;
}

/* Off the interrupts, motor off.  left = 0: another program took INT 13h or
   08h after this one and must go first. */
static int left;
static void __far work_leave(void) {
  left = 0;
  if (_dos_getvect(0x13) != (void (__interrupt __far *)())new13 || _dos_getvect(0x08) != (void (__interrupt __far *)())new08)
    return;
  drive.last_use_us = 0;
  drive.motor_off_ms = 0;
  isa8888_floppy_poll(f);
  isa8888_svc_close(&svc);
  sh->guard = IT8SH_LOOK(it8_alias);
  _dos_setvect(0x13, old13);
  _dos_setvect(0x08, old08);
  *BDA_EQUIP = old_equip;
  left = 1;
}

static void __interrupt __far new13(union INTPACK p) {
  if (p.h.dl != 0)
    _chain_intr(old13);
  if (p.h.ah == FD_CALL) {
    p.w.flags &= ~INTR_CF;
    switch (p.h.al) {
    case 0:   /* here? */
      p.w.ax = FD_ID;
      p.w.bx = FD_VERSION;
      p.w.es = _psp;
      break;
    case 1:   /* leave */
      p.w.ax = 0;
      if (!busy) {
        busy = 1;
        on_stack(work_leave, STACK_TOP);
        busy = 0;
        if (left)
          p.w.ax = FD_ID;
      }
      p.w.es = _psp;
      break;
    case 2:
      p.w.ax = FD_ID;
      p.w.es = FP_SEG(&st);
      p.w.bx = FP_OFF(&st);
      p.w.cx = FP_OFF(stk);
      break;
#ifdef FD_SIM
    case 3:   /* the simulated disk: CL = 0 none, 1 writable, 2 protected; CH = sectors a track */
      sim_disk_state = p.h.cl;
      if (p.h.ch)
        sim_disk_spt = p.h.ch;
      break;
    case 4:
      p.w.cx = sim_disk_spt;
      p.w.dx = sim_faults;
      p.w.es = FP_SEG(sim_fault_text);
      p.w.bx = FP_OFF(sim_fault_text);
      break;
#endif
    }
    return;
  }
  if (busy) {   /* another resident program came in between */
    p.h.ah = 0x80;
    p.w.flags |= INTR_CF;
    return;
  }
  busy = 1;
  r.ah = p.h.ah; r.al = p.h.al;
  r.ch = p.h.ch; r.cl = p.h.cl;
  r.dh = p.h.dh;
  r.es = p.w.es; r.bx = p.w.bx; r.di = p.w.di;
  on_stack(work13, STACK_TOP);
  p.h.ah = r.ah; p.h.al = r.al;
  if (p.h.ah == 0 && r.cl != p.h.cl) {   /* 08h: only it changes CL */
    p.h.ch = r.ch; p.h.cl = r.cl;
    p.h.dh = r.dh; p.h.dl = 1;
    p.w.bx = r.bx;
  }
  p.w.es = r.es; p.w.di = r.di;
  if (r.cf)
    p.w.flags |= INTR_CF;
  else
    p.w.flags &= ~INTR_CF;
  busy = 0;
}

/* ---- the program part ---- */
#pragma code_seg("TRANS_TEXT", "TRANS")


static int resident(u8 what, union REGS *o, struct SREGS *s) {
  union REGS i;
  memset(&i, 0, sizeof i);
  memset(s, 0, sizeof *s);
  i.h.ah = FD_CALL;
  i.h.al = what;
  int86x(0x13, &i, o, s);
  return o->x.ax == FD_ID;
}

static int show(void) {
  union REGS o;
  struct SREGS s;
  const fd_stats *p;
  const u8 *k;
  unsigned free_stk = 0;
  if (!resident(2, &o, &s)) {
    say("fd8888 is not loaded.\r\n");
    return 1;
  }
  p = (const fd_stats *)MK_FP(s.es, o.x.bx);
  k = (const u8 *)MK_FP(s.es, o.x.cx);
  while (free_stk < FD_STACK && k[free_stk] == 0xA5)
    ++free_stk;
  say_n("BIOS calls for A:   ", p->calls, 10);
  say_n("\r\nsectors read        ", p->sectors_read, 10);
  say_n("\r\nsectors written     ", p->sectors_written, 10);
  say_n("\r\ntracks formatted    ", p->tracks_formatted, 10);
  say_n("\r\ncalls that failed   ", p->errors, 10);
  if (p->errors) {
    say_n("  (the last: function ", p->last_fn, 16);
    say_n("h, error ", p->last_err, 16);
    say("h)");
  }
  say_n("\r\ncard accesses       ", p->accesses, 10);
  say_n("\r\nthe slowest took    ", p->max_us, 10);
  say_n(" us\r\nstack never used    ", free_stk, 10);
  if (share_open() && (sh->deferred || sh->during_fdc)) {
    say_n("\r\nwith the GUS        ", sh->deferred, 10);
    say_n(" uploads waited for a track, ", sh->by_cpu, 10);
    say_n(" went by the CPU then,\r\n                    ", sh->during_fdc, 10);
    say_n(" of its accesses came during a track, a track waited ", sh->fdc_waits, 10);
    say(" times");
  }
  if (p->stopped) {
    say_n("\r\nSTOPPED: an access at ", p->slow_port, 16);
    say_n("h took ", p->slow_us, 10);
    say(" us. Power off at the wall for 30 seconds.");
  } else if (share_open() && sh->stopped) {
    say("\r\nSTOPPED: another driver had a slow access (gus8888 /s, ne8888 /s). Power off at the wall for 30 seconds.");
  }
  say("\r\n");
  return p->errors || p->stopped || (sh && sh->stopped) ? 2 : 0;
}

static int unload(void) {
  union REGS o;
  struct SREGS s;
  if (!resident(0, &o, &s)) {
    say("fd8888 is not loaded.\r\n");
    return 1;
  }
  if (!resident(1, &o, &s)) {
    say("Another resident program was loaded after fd8888: take that one out first.\r\n");
    return 1;
  }
  free_program(s.es);
  say("fd8888 is out of memory. DOS has no drive A: now.\r\n");
  return 0;
}

#ifndef FD_SIM
/* In virtual 8086 mode (JEMMEX) the card's DMA still goes to physical
   addresses: the buffer must be where its address says.  VCPI knows.
   Windows' DOS box has no VCPI. */
extern u32 vcpi_page(unsigned page);
#pragma aux vcpi_page = \
  ".386" \
  "mov ax,0DE06h" \
  "int 67h" \
  "or ah,ah" \
  "jz ok" \
  "xor edx,edx" \
  "dec edx" \
  "ok: mov ax,dx" \
  "shr edx,16" \
  parm [cx] value [dx ax] modify [bx];
static int dma_is_there(void) {
  u32 a;
  if (*(u32 IT8_FAR *)MK_FP(0, 0x67 * 4) == 0)
    return 0;
  for (a = dma_phys & 0xFFFFF000ul; a < dma_phys + FD_DMA_BYTES; a += 4096ul)
    if ((vcpi_page((unsigned)(a >> 12)) & 0xFFFFF000ul) != a)
      return 0;
  return 1;
}
#endif

/* A block that does not cross a 64 KB line; what it holds stays with this
   program when it goes resident. */
static int dma_alloc(void) {
  unsigned a, b = 0, paras = FD_DMA_BYTES / 16u;
  if (alloc_top(paras, &a) != 0)
    return 0;
  if (((a & 0xFFFu) + paras) > 0x1000u) {
    if (alloc_top(paras, &b) != 0)
      return 0;
    _dos_freemem(a);
    a = b;
  }
  dma = (u8 IT8_FAR *)MK_FP(a, 0);
  dma_phys = (u32)a << 4;
  return ((a & 0xFFFu) + paras) <= 0x1000u;
}

/* DOS looked at its drives when it started and found no floppy drive, so it
   takes A: for a 360K one.  Tell it (as DRIVPARM in CONFIG.SYS would) that this
   is a 1.2 MB drive without a changed-disk line; FORMAT goes by it.  Disks are
   read by their own boot sector either way.  DOS 3.2 on. */
static void tell_dos(void) {
  static u8 b[0x28 + 15 * 4];
  static const u8 head[] = { 0x04, 1, 0, 0, 80, 0, 0,          /* 1.2 MB drive, 80 cylinders */
                             0, 2, 1, 1, 0, 2, 224, 0, 0x60, 9, 0xF9, 7, 0, 15, 0, 2, 0 }; /* its disk */
  union REGS q;
  struct SREGS s;
  unsigned i;
  if (_osmajor < 3 || (_osmajor == 3 && _osminor < 20))
    return;
  memcpy(b, head, sizeof head);
  b[0x26] = 15;
  for (i = 0; i < 15u; ++i) {
    b[0x28 + i * 4u] = (u8)(i + 1u);
    b[0x28 + i * 4u + 3u] = 2;   /* 512 bytes */
  }
  memset(&q, 0, sizeof q);
  segread(&s);
  q.x.ax = 0x440D;
  q.x.bx = 1;
  q.x.cx = 0x0840;
  q.x.dx = FP_OFF(b);
  s.ds = FP_SEG(b);
  int86x(0x21, &q, &q, &s);
}

/* Protected mode bit: EMM386 or a Windows DOS box */
extern unsigned read_msw(void);
#pragma aux read_msw = 0x0F 0x01 0xE0 value [ax];

static unsigned boot_drive(void) {
  union REGS q;
  q.x.ax = 0x3305;
  q.x.dx = 0;
  int86(0x21, &q, &q);
  return q.h.dl;
}

#ifdef FD_SIM
#include "fd8888_sim.c"
#endif

int main(void) {
  char **argv = trans_argv;
  int argc;
  isa8888_platform pl;
  isa8888_svc_opts so;
  isa8888_floppy_opts fo;
  union REGS o;
  struct SREGS sr;
  const char IT8_FAR *a;
  u8 m = 0;
  int i;

  trans_keep((unsigned)FP_SEG((void __far *)main));
  argc = trans_args();
  a = trans_env("IT8ALIAS");
  if (a && *a)
    it8_alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  for (i = 1; i < argc; ++i) {
    if (!stricmp(argv[i], "/u"))
      return unload();
    if (!stricmp(argv[i], "/s"))
      return show();
#ifdef FD_SIM
    if (fd_sim_arg(argv[i], &i))
      continue;
    if (i < 0)
      return -i - 1;
#endif
    say("fd8888: the floppy drive on the ISA8888 as drive A:\r\n"
        "  it8dos setup   first, once after the PC was switched on\r\n"
        "  fd8888         load it\r\n"
        "  fd8888 /s      what it did so far\r\n"
        "  fd8888 /u      take it out of memory\r\n");
    return strcmp(argv[i], "/?") ? 1 : 0;
  }
  if (resident(0, &o, &sr)) {
    say("fd8888 is loaded already.\r\n");
    return 0;
  }
  if (boot_drive() == 1) {
    say("DOS was started from drive A:, so A: is taken. Start DOS from a stick that is drive C:.\r\n");
    return 1;
  }
  if (old_gus8888()) {
    say("This gus8888 is an old one that does not share the card. Use both from the same build.\r\n");
    return 1;
  }
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\r\n");
    return 1;
  }
#ifdef FD_SIM
  if (!fd_sim_setup())
    return 1;
#endif
#ifndef FD_QEMU
  if (!find_it8888())
    return 1;
#endif
  if (pg8888_here())
    return 1;
  if (!share_open()) {
    say("Not enough memory, or drivers of different versions. Use gus8888 and fd8888 from the same build.\r\n");
    return 1;
  }
  if (sh->stopped) {
    say("The card took too long to answer before. Power off at the wall for 30 seconds.\r\n");
    return 1;
  }
  if (!dma_alloc()) {
    say("Not enough memory.\r\n");
    return 1;
  }
#ifndef FD_SIM
  if ((read_msw() & 1u) && !dma_is_there()) {
    say("This DOS runs in protected mode, and the card's DMA cannot work there (a Windows DOS box?).\r\n");
    return 1;
  }
#endif

  memset(&pl, 0, sizeof pl);
  pl.io_read8 = p_r8;
  pl.io_write8 = p_w8;
  pl.cfg_read = p_cfr;
  pl.cfg_write = p_cfw;
  pl.ticks_us = p_ticks;
  pl.dma_size = FD_DMA_BYTES;
  pl.dma_phys = dma_phys;
  pl.dma_write = p_dmaw;
  pl.dma_read = p_dmar;
  memset(&so, 0, sizeof so);
  so.channel_allow = 0x04;       /* the floppy's */
  so.slow_us = 0x7FFFFFFFul;     /* took() decides: it does not count interrupts */
  memset(&fo, 0, sizeof fo);
  fo.base = (u16)(it8_alias + 0x7F0u);
  fo.retries = 2;                /* DOS tries each call again itself */
  fo.motor_off_ms = FD_MOTOR_MS;
  fo.slow_us = 0x7FFFFFFFul;
  if (isa8888_svc_open(&svc, &pl, &so) != ISA8888_SVC_OK) {
    say("The IT8888 does not answer.\r\n");
    return 1;
  }
  sh->guard = (u16)(fo.base + ISA8888_FDC_REG_MSR);
  turns_on();
  f = isa8888_floppy_create(&be, &fo, NULL, 0);
  if (!f || be.port_read(be.ctx, sh->guard, &m) || m == 0xFF) {
    sh->guard = IT8SH_LOOK(it8_alias);
    say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\r\n"
                : "No floppy controller answers.\r\n");
    return 1;
  }

  memset(stk, 0xA5, sizeof stk);
  old_equip = *BDA_EQUIP;
  if (old_equip & 1u)
    say("The BIOS has a drive A: of its own (a USB floppy?). It is replaced until fd8888 /u.\r\n");
  old13 = _dos_getvect(0x13);
  old08 = _dos_getvect(0x08);
  _dos_setvect(0x13, new13);
  _dos_setvect(0x08, new08);
  *BDA_EQUIP = (u16)((old_equip & ~0x00C1u) | 1u);   /* one floppy drive */
  tell_dos();
  _dos_freemem(*(u16 IT8_FAR *)MK_FP(_psp, 0x2C));
  *(u16 IT8_FAR *)MK_FP(_psp, 0x2C) = 0;
  {
    /* up to the end of the stack, which is the last thing in the data segment;
       the C library's heap behind it is not used any more */
    u16 paras = (u16)(FP_SEG(&st) + ((_STACKLOW + 15u) >> 4) - _psp);
    say_n("Drive A: is the floppy drive on the ISA8888 now. fd8888 uses ", (paras + FD_DMA_BYTES / 16u) / 64u + 1u, 10);
    say(" KB; fd8888 /u takes it out.\r\n");
    _dos_keep(0, paras);
  }
  return 0;
}

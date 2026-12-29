/* SPDX-License-Identifier: MIT */
/*
 * isa8888_bridge core.  See isa8888_bridge.h and ../README.md.
 *
 * Bring-up rules from DDMA_PROVEN_2026-12-01.md that this file enforces:
 *
 *  1. Nothing here ever reads the IT8888 DDMA slave window or its config
 *     space.  Completion is detected on the ISA device (GF1 reg 41h) or
 *     predicted from the DSP sample rate.
 *  2. The moment a transfer is known to be complete the very next bridge
 *     access is ddma_finish (mask + master clear, posted writes).
 *  3. A DDMA channel is only ever unmasked for the one channel the card is
 *     configured on, and only 1 or 3 (the channels with a DREQ source).
 *  4. If the IT8888 stops answering after a finish the bridge goes dead and
 *     refuses every further access until the emulator is restarted.
 *  5. (SB, 2026-12-12) Never leave the card's channel masked while the card
 *     may still be asking for a byte.  PicoGUS v4.1.1: D0h and a DSP reset
 *     keep the request the card's DMA state machine already holds (DREQ
 *     stays high until one more DACK); a finish under a playing card leaves
 *     that DREQ pending, and the next command after such a stop froze
 *     (sb-step-test 7 16:27:36 -> 16:28:12).  So: stop the card while the
 *     channel is live (guest DAh + last block, D0h, DSP reset), give the live
 *     channel SB_DRQ_SETTLE_US to serve the last request, then finish; while
 *     the guest has its channel masked, keep the real one live on silence.
 *     A finish immediately followed by a re-arm (segment boundary) is the
 *     proven exception: the card waits a few ms, then is served.
 */
#include "isa8888_bridge.h"
#include "isa8888_gf1.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 8237 state the stream mapping was built from at arm time. */
typedef struct stream_map {
  uint32_t page_base;
  uint32_t page_len;  /* 64 KB; 128 KB for a 16-bit channel.  Everything here is in bytes */
  uint32_t start_addr;
  uint32_t rem0;      /* bytes left before the first terminal count */
  uint32_t base_addr;
  uint32_t base_len;
  int autoinit;
} stream_map;

#define ISA8888_TRACE_N 256u

typedef struct sb_run {
  int active;
  int autoinit;      /* DSP auto-init: IRQ every block, never stops */
  int exit_auto;     /* 0xDA seen: stop at the next block boundary */
  int silence;       /* DSP 0x80: no DMA, just an IRQ after the duration */
  int paused;        /* DSP 0xD0 */
  int wait_unmask;   /* 8237 channel is masked, arm when it is unmasked */
  uint32_t block;    /* bytes per IRQ */
  uint32_t rate;     /* DMA bytes per second */
  uint32_t into_block; /* bytes of the current block already played */
  /* current DDMA segment */
  uint32_t seg_len;  /* bytes until the planned end of this segment */
  uint32_t armed_len;/* bytes actually armed (seg_len + slack) */
  uint32_t reported; /* bytes of this segment already applied to the 8237 */
  uint64_t t0;       /* host time the segment started */
  stream_map map;
  int ring;          /* armed as an 8237 auto-init ring (cfg.sb_ring) */
  uint32_t ring_len; /* = the guest's auto-init buffer length */
  /* rule 5 */
  int hold;          /* real channel live on silence: guest's channel masked */
  int hold_ring;     /* ... as an auto-init ring (else a re-armed segment) */
  uint32_t hold_len;
  uint64_t hold_t0;
  int stopping;      /* DAh: last block crossed; finish at stop_at */
  uint64_t stop_at;
} sb_run;

/* SB session ring (bridge option (a), 2026-12-13).  All positions are
   absolute counts of bytes the card has taken from the host ring since the
   arm; ring offset = count % len. */
typedef struct sb_ses {
  unsigned gch;      /* the transfer's channel in the guest, 0 = cfg.dma */
  int loose;         /* the card was stopped mid-transfer since the arm: its place in the ring is an estimate */
  uint64_t t_loose;  /* ... at this time */
  int on;            /* channel armed for the session */
  int exiting;       /* ses_exit / emergency stop: the one finish allowed */
  uint32_t len;      /* host ring bytes */
  uint64_t c_base;   /* card bytes taken at t_anchor */
  uint64_t t_anchor; /* host us */
  uint64_t t_svc;    /* host us of the last ses_service call */
  int unsure;        /* since the last anchor: a service gap over 2 ms (emulator stall) or a
                        mixer poll not made (guest not yet acknowledged, index not 82h): a card
                        IRQ seen now may be old */
  int clocking;      /* the card is playing (taking bytes at rate) */
  uint32_t rate;     /* card bytes per second (rate_m / 1000) */
  uint64_t rate_m;   /* card bytes per 1000 s: the position clock (sb_clock_steer: model x steering) */
  uint64_t model_m;  /* sb_clock_steer: the firmware rate for this transfer, bytes per 1000 s */
  int32_t steer_ppm; /* sb_clock_steer: measured against the model; kept across transfers (the card's own clock) */
  int st;            /* sb_clock_steer: SB Pro stereo at the start command (mixer 0Eh bit 1) */
  int cmd8;          /* the start command is a pre-SB16 8-bit one (the time constant drives it) */
  int f_valid;       /* steering reference: a fresh card IRQ since the last freeze */
  uint64_t f_pos, f_t; /* ... its card position (bytes) and host time */
  uint64_t t_sure;   /* host time of the last sure anchor (start command, fresh card IRQ) */
  /* per-transfer report (2026-12-14, the 91h mystery): what the bridge already knows */
  uint32_t x_polls;  /* mixer 82h polls in this transfer */
  int x_clk;         /* the clock was started for it (the command's last byte landed) */
  int x_masked0;     /* the guest's channel was masked at the start */
  int x_unmasked;    /* ... and was unmasked later (ses_mask) */
  uint16_t x_gcnt0;  /* the guest's (emulated) 8237 current count at the start */
  int x_reported;
  uint32_t div;      /* ADPCM: DSP rate / DMA byte rate */
  /* current guest transfer */
  int xfer;          /* a 14h/1Ch/... transfer runs or is paused */
  int autoinit, exit_auto, paused, masked;
  uint64_t s0;       /* card bytes at the transfer's first byte */
  uint64_t s0b;      /* block origin: s0 + bytes the card took without
                        counting them (the one served after D0h) */
  uint32_t n;        /* single cycle: bytes; auto-init: block (48h) */
  uint64_t reported; /* transfer bytes applied to the emulated 8237 */
  uint32_t irq_n;    /* block ends raised to the guest */
  uint32_t card_n;   /* block ends of the card seen (its IRQ, or timed) */
  uint32_t lag;      /* auto-init: the guest's view runs this many bytes
                        behind the card (SES_LAG_US) */
  uint64_t map_j0;   /* transfer byte that the map's stream byte 0 is */
  stream_map map;
  int looks;         /* the guest read its 8237 in this transfer */
  uint64_t looked;   /* ... and saw this position (transfer bytes) */
  uint64_t looked_k; /* ... when the card was here */
  uint32_t full_for; /* the same for the reserve used up */
  uint32_t held_for; /* irq_n + 1 of the last hold counted */
  int guest_acked;   /* the guest read 2xEh since the last raise */
  uint64_t t_unlooked; /* sb_hold: the guest acknowledged then and has not looked at its 8237 since; 0 = it has */
  int card_irq;      /* mixer 82h answers: card IRQs are used */
  unsigned ff;       /* FFh from it, one after the other */
  int stale;         /* a timed raise came first: a late card IRQ may still be pending */
  uint64_t t_feed;   /* host us of the last feed */
  uint64_t fed_to;   /* auto-init: guest data is kept in the ring up to here */
  uint64_t sil_to;   /* ... and silence after it up to here */
  uint64_t tap_from, tap_to; /* cfg.sb_tap: transfer bytes recorded in br->tap */
  int sc_counted;    /* this transfer counted in stats.sb_ses_sc_loop */
  /* SB16 16-bit transfer (DSP Bxh, 2026-12-14, NOT YET RUN ON THE CARD):
     PicoGUS v4.1.1 sbdsp.cpp raises irq_16_pending = mixer 82h bit 1,
     acknowledged by a read of 2xFh; the data goes over the same 8-bit DMA
     channel, two bytes a mono frame.  0 for every other transfer, so SB 2.0
     and SB Pro play exactly as before. */
  int w16;
  /* the DMA lent to another card (backend dma_wanted, 2026-12-27) */
  uint64_t final_to; /* sb_lag_final: the ring is final up to here */
  uint8_t keep[1024]; /* ... and those bytes, while the ring is armed anew */
  uint64_t ring0;    /* the card position that is slot 0 of the ring */
  int away;          /* the ring is not armed now; everything else stays */
  int going;         /* ... it still is, for its last byte: SES_GO_US */
  int away_play;     /* the bridge paused the card for that */
  uint8_t hold[16];  /* DSP bytes that wait for the ring: the last one of a start command, and what came behind it */
  unsigned hold_n;
  uint64_t t_busy;   /* host us when the card last played */
  uint64_t t_want;   /* the other card waits since then, 0 = it does not */
  uint64_t t_away;
} sb_ses;

/* A GUS DDMA upload from its kick to its finish. */
typedef struct gus_xfer {
  uint8_t kick, hw_kick;
  uint32_t n, first_ms;
  uint64_t t_kick;
  int lvl;
  uint32_t page_base;      /* the guest's 8237 at the kick */
  uint16_t base_addr, base_count;
  /* results */
  int tc, polls, slow;
  uint64_t t_tc, t_fin;
  uint32_t retries, cfg54, cmdstat;
} gus_xfer;
#define GUS_WQ 256u

struct isa8888_bridge {
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_host host;
  isa8888_stats stats;

  int dead;
  int dma_ok;
  int armed;
  uint32_t buf_size;
  uint8_t *shadow;  /* copy of what is in the host DMA buffer */
  uint8_t *scratch;
  uint8_t *tap;     /* cfg.sb_tap: 64 KB of transfer bytes as the guest's 8237 delivered them */
  unsigned warned;  /* bit per one-shot warning */

  /* GUS */
  uint8_t gus_reg;
  uint8_t gus_mixctl;
  const char *skip_why;    /* reason of the last logged skip (repeats are counted, not logged) */
  uint32_t skip_repeats;   /* skips with that reason since it was logged */
  uint8_t gus_tc_latch;   /* TC seen by the bridge, not yet read by the guest */
  uint8_t gus_irq_latch;  /* DMA TC IRQ pending for the guest */
  uint8_t gus_kick_pending;
  uint8_t gus_kick_val;
  /* gus_async: while xf_run is set the job alone uses the card and the rest of
     this struct; the emulator's thread only touches xf_run and the queue */
  int xf_run;
  gus_xfer xf;
  uint8_t wq_reg;          /* GF1 register selected once the queue is written */
  uint32_t wq_n;
  uint16_t wq_port[GUS_WQ];
  uint8_t wq_val[GUS_WQ];
  /* an upload that waits for be.arm_ready: its data is in scratch */
  uint8_t df_on, df_kick;
  uint8_t df_pio;          /* ... or one that goes out by port writes, a slice at each tick (gus_pio_slice_us) */
  uint32_t df_n, df_addr;  /* bytes, and where they go in the card's DRAM */
  uint32_t df_pos, df_written; /* df_pio: how far it is */
  uint64_t df_next;            /* ... and no slice before this: half of the time is the guest's */
  uint64_t df_t;           /* host us of the kick */
  isa8888_dma_state df_st; /* the guest's 8237 at the kick */
  uint8_t gus_irq_level;
  uint32_t gus_poll_phase; /* ticks since the last status-port read */

  /* NE2000: shadows of what the guest wrote, so the bridge's own ISR poll
     never changes the 8390's register page and knows the IMR (a page 2
     register: reading it back would mean a page switch behind the guest). */
  uint8_t ne_page;         /* CR bits 7:6 as the guest last set them */
  uint8_t ne_imr;          /* IMR (page 0 reg 0Fh write) */
  uint8_t ne_irq_level;    /* guest IRQ line as the bridge drives it */
  uint32_t ne_poll_phase;
  /* the card in an 8-bit slot, shown to the guest as the 16-bit card it is */
  uint8_t ne8;             /* 1: DCR stays in byte mode on the card */
  uint8_t ne8_word;        /* 1: a 16-bit host cycle at the data port moves two bytes */
  uint8_t ne_dcr;          /* DCR as the guest wrote it */
  uint8_t ne_pstop;        /* PSTOP as the guest wrote it */
  uint8_t ne_rsar[2];
  uint8_t ne_rbcr[2];
  uint16_t ne_raddr;       /* remote DMA address of the next data byte */
  uint16_t ne_left;        /* remote DMA bytes the card still has to move */
  uint64_t t_last_finish;  /* host us when the last DDMA finish returned (0 = none) */
  uint32_t gus_uploads;    /* GUS uploads armed so far */
  uint16_t gus_r42, gus_r43, gus_r44; /* guest's DMA start / DRAM address regs */
  uint8_t gus_serviced;     /* guest touched the IRQ sources since the last raise (irq_line: 1 + the looks since) */
  uint8_t gus_4c;           /* the guest's last 4Ch: bit 2 = the card's interrupt on */
  int irq_line;             /* the card's real interrupt is used: no status polls by the ticks (isa8888_set_irq_line) */
  uint8_t gus_voice;        /* guest's voice select (2x2), for the IRQ trace */
  uint64_t gus_vtrace_t;     /* real time of the last traced voice control write */
  uint8_t gus_wlo, gus_rlo;  /* irq trace: last data-low byte written / read (16-bit regs) */
  uint8_t gus_lo_pending;    /* the guest wrote 3x4 and not yet 3x5 */
  uint16_t gus_vr[32][14];   /* last value the guest wrote to each voice register 00-0D */
  uint64_t gus_watch_t;      /* voice watch: real time of the last sample */
  uint32_t gus_watch_logged;
  uint64_t gus_vwrite_t;     /* real time of the last voice register execute */
  isa8888_port_op *bq;       /* queued port writes (GUS PIO batching) */
  unsigned bq_n;
  int batching;              /* raw writes go to bq, not straight to the bus */
  uint8_t card41;           /* what the card's reg 41h holds, as far as we know */
  uint8_t *dram_shadow;     /* PIO mode: GUS DRAM bytes the bridge wrote */
  uint8_t *dram_valid;      /* bit per DRAM byte: shadow is current */
  uint8_t *gv;              /* GUS DRAM read check: what the guest put in DRAM */
  uint8_t *gv_valid;        /* bit per DRAM byte: gv is known */
  uint8_t *gv_dma;          /* bit per DRAM byte: gv came from an upload (else a poke) */
  uint32_t gv_logged;       /* sizing lines logged so far */
  uint32_t gv_bad_logged;   /* mismatch lines logged so far */
  uint32_t gv_up_addr, gv_up_n; /* the last upload's DRAM range */

  /* SB */
  uint8_t dsp_cmd;
  uint8_t dsp_args[4];
  uint8_t dsp_need, dsp_have;
  uint8_t dsp_in_cmd;
  uint8_t dsp_highspeed;
  uint8_t dsp_swallow;  /* this command's effect is there already: not sent */
  uint8_t dsp_reset_high;
  uint8_t sb_just_started; /* a run began during the current DSP write */
  uint8_t sb_w16_next;     /* the start command being parsed is a 16-bit Bxh */
  uint8_t opl_idx;         /* AdLib: the last register selected at 388h */
  uint8_t opl_timers;      /* AdLib: bit 0 timer 1, bit 1 timer 2 running (from the game's reg 4 writes) */
  uint8_t opl_idle_st;     /* AdLib: the card's status with no timer flag (learned from its first status read) */
  uint8_t opl_idle_known;  /* ... learned */
  uint8_t opl_gidx[2];     /* AdLib: the register the game selected, bank 0 (388h) and bank 1 (38Ah) */
  int16_t opl_csel[2];     /* AdLib: the register selected on the card (-1 unknown) */
  uint8_t opl_sh[2][256];  /* AdLib: the value each register holds on the card */
  uint32_t opl_log_n;      /* AdLib: guest data writes logged ("sb opl log") */
  uint32_t dsp_log_n;      /* DSP commands and resets logged ("sb dsp log") */
  unsigned card_ch;        /* the card's channel for the session ring, 0 = cfg.dma */
  int d16;                 /* cfg.dma16 and the card's own 16-bit channel in use */
  uint8_t sb_mix81, sb_mix81_old, sb_mix81_set; /* mixer 81h now, before, and written by d16_card_on */
  uint8_t sb_mixinit_done; /* "sb mixer fm/voice" written */
  uint16_t sb_tc_prev;     /* the guest's previous 40h time constant + 1; 0: none yet */
  uint8_t opl_shk[2][32];  /* ... known (bit per register) */
  uint8_t sb_reply_wait;   /* sb_self_ack: a DSP command that replies was sent; cleared at a 2xAh read */
  uint8_t mix_restoring;   /* sb_mix_restore's write: counted on its own, not as a bridge write */
  uint8_t in_card_stop;    /* sb_card_stop running (no recursion from io_time) */
  uint8_t r6_wpend;        /* SB: the last card access was a write (rule 6) */
  uint8_t rw_pend;         /* SB: the last card access was a write made while the card was in a transfer */
  uint8_t in_protect;      /* SB: inside the read after write (no nesting) */
  uint8_t sb_gw_logged;    /* SB: game writes during a transfer logged so far */
  uint8_t r6_block;        /* SB: a guard read failed: no more DDMA IOCTLs */
  uint64_t t_reset_hi;     /* host us when the guest's DSP reset 1 reached the card */
  uint32_t sb_tc_rate;   /* bytes/s from time constant (0x40) */
  uint32_t sb16_rate;    /* samples/s from 0x41 */
  uint32_t sb_block;     /* bytes, from 0x48 */
  sb_run run;
  sb_ses ses;
  uint8_t ses_arm_due;   /* arm the session ring once the current DSP byte has landed */
  uint8_t ses_arm_by;    /* the DSP command that set ses_arm_due (40h, or SB16 41h/42h): log text only */
  int sb_mix_idx;        /* guest's last mixer index (base+4), -1 = none yet */
  uint8_t sb_mix0e;      /* the game's last mixer 0Eh write (bit 1: SB Pro stereo); 0 after a mixer reset */
  uint32_t sb_mix_logged; /* game mixer data writes logged (with sb_dsp_log) */
  int sb_card_mix_idx;   /* the index last written to the card's 2x4 by anyone, -1 = unknown */
  uint8_t guest_io;      /* inside isa8888_io_read/write: the access is the guest's */

  /* joystick port 201h (host.guest_us) */
  uint32_t joy_axis[4];  /* us each one-shot stays high, JOY_NEVER = no gamepad there */
  uint64_t joy_t;        /* host us of the last measurement */
  uint64_t joy_btn_t;    /* ... and of the last look at the buttons */
  uint64_t joy_g0;       /* guest us of the game's last write to the port */
  uint8_t joy_known, joy_fired, joy_btn;

  /* What a game left playing on parts with nothing of their own at exit */
  uint8_t snd_last_w;    /* generic card: the last access was a write */
  uint16_t snd_psg;      /* the guest port of its Tandy chip, 0 = not used */
  uint16_t snd_cms;      /* the guest base of its CMS chips, 0 = not used */
  uint8_t snd_midi;      /* it sent MIDI data */

  /* MIDI port 330h/331h (cfg.midi_irq): the interrupt of its intelligent mode */
  uint64_t midi_t;       /* host us of the guest's last access to it */
  uint8_t midi_uart;     /* the guest switched it to UART mode: no interrupts */
  uint8_t midi_run;      /* it asks by itself: 1 = it plays, 2 = clock to host */
  uint8_t midi_two;      /* the last command is answered with two bytes */
  uint8_t midi_line;     /* the interrupt line, as the guest has it */
  uint8_t snd_opl_reg[2], snd_opl_used;
  uint8_t snd_opl_key[2][10]; /* B0h-B8h, and BDh, as written */
  /* Trace ring (2026-12-13, after the 189 s slow access): the last
     ISA8888_TRACE_N card accesses and bridge events, dumped to the log when
     the bridge stops on a slow access. */
  struct {
    uint64_t t;     /* host us */
    uint32_t dur;   /* us the call took */
    uint32_t a, b;  /* port and value, or offset and length, ... */
    char kind;      /* see tr_kind_name */
  } tr[ISA8888_TRACE_N];
  unsigned tr_n;    /* entries written so far (index = tr_n % N) */
};

enum {
  WARN_GUS_READBACK = 1u << 0,
  WARN_DMA16 = 1u << 1,
  WARN_DIR = 1u << 2,
  WARN_SB_RECORD = 1u << 3,
  WARN_SB_16BIT = 1u << 4,
  WARN_NO_DMA = 1u << 5,
  WARN_UNMAPPED = 1u << 6
};

/* ------------------------------------------------------------------ misc */

static void logf_(isa8888_bridge *br, int level, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  if (!br->host.log)
    return;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  br->host.log(br->host.ctx, level, buf);
}

static void warn_once(isa8888_bridge *br, unsigned bit, const char *msg) {
  if (br->warned & bit)
    return;
  br->warned |= bit;
  logf_(br, ISA8888_LOG_WARN, "%s", msg);
}

static int map_port(const isa8888_bridge *br, uint16_t port, uint16_t *hostp) {
  int i;
  for (i = 0; i < br->cfg.n_ranges; ++i) {
    const isa8888_port_range *r = &br->cfg.ranges[i];
    if (port >= r->guest_first && port <= r->guest_last) {
      if (hostp)
        *hostp = (uint16_t)(r->host_first + (port - r->guest_first));
      return 1;
    }
  }
  return 0;
}

static void ddma_finish(isa8888_bridge *br);
static void snd_silence(isa8888_bridge *br);
static uint8_t joy_read(isa8888_bridge *br);
static void joy_write(isa8888_bridge *br);
static int joy_is(const isa8888_bridge *br, uint16_t port);
static void snd_note(isa8888_bridge *br, uint16_t port, uint8_t val);
static void midi_note(isa8888_bridge *br, uint16_t port, uint8_t val);
static void midi_after(isa8888_bridge *br, uint16_t port, int write, uint8_t val);
static void midi_tick(isa8888_bridge *br);
static void sb_card_stop(isa8888_bridge *br, const char *why);

/* kinds: R/W guest port read/write, r/w the bridge's own, g rule 6 guard
   read, B port batch (a = ops), M host ring write (a = offset, b = length;
   host memory only), I guest IRQ raised, A DDMA arm (b = count), F DDMA
   finish */
static void tr_add(isa8888_bridge *br, char kind, uint32_t a, uint32_t b, uint64_t t, uint64_t dur) {
  unsigned i = br->tr_n++ % ISA8888_TRACE_N;
  br->tr[i].t = t;
  br->tr[i].dur = (uint32_t)(dur > 0xFFFFFFFFu ? 0xFFFFFFFFu : dur);
  br->tr[i].a = a;
  br->tr[i].b = b;
  br->tr[i].kind = kind;
}

static const char *tr_kind_name(char k) {
  switch (k) {
  case 'R': return "guest read ";
  case 'W': return "guest write";
  case 'r': return "bridge read ";
  case 'w': return "bridge write";
  case 'g': return "guard read ";
  case 'B': return "port batch ";
  case 'M': return "ring write ";
  case 'I': return "guest IRQ  ";
  case 'A': return "DDMA arm   ";
  case 'F': return "DDMA finish";
  default: return "?";
  }
}

/* The trace ring, oldest first, times relative to the last entry. */
static void tr_dump(isa8888_bridge *br, const char *why) {
  unsigned n = br->tr_n < ISA8888_TRACE_N ? br->tr_n : ISA8888_TRACE_N, k;
  unsigned first = br->tr_n - n;
  uint64_t tl;
  if (!n)
    return;
  tl = br->tr[(br->tr_n - 1u) % ISA8888_TRACE_N].t;
  logf_(br, ISA8888_LOG_INFO, "trace: the last %u card accesses and bridge events before %s "
        "(time in ms relative to the last one; dur = how long the call took)", n, why);
  for (k = 0; k < n; ++k) {
    const unsigned i = (first + k) % ISA8888_TRACE_N;
    const char kind = br->tr[i].kind;
    const double rel = -(double)(tl - br->tr[i].t) / 1000.0;
    if (kind == 'M')
      logf_(br, ISA8888_LOG_INFO, "trace %3u %10.3f ms  %s  offset %05X, %u bytes, dur %u us",
            k, rel, tr_kind_name(kind), (unsigned)br->tr[i].a, (unsigned)br->tr[i].b, (unsigned)br->tr[i].dur);
    else if (kind == 'I' || kind == 'A' || kind == 'F' || kind == 'B')
      logf_(br, ISA8888_LOG_INFO, "trace %3u %10.3f ms  %s  %u %u, dur %u us",
            k, rel, tr_kind_name(kind), (unsigned)br->tr[i].a, (unsigned)br->tr[i].b, (unsigned)br->tr[i].dur);
    else
      logf_(br, ISA8888_LOG_INFO, "trace %3u %10.3f ms  %s  %03Xh %s %02X, dur %u us",
            k, rel, tr_kind_name(kind), (unsigned)br->tr[i].a,
            (kind == 'W' || kind == 'w') ? "=" : "->", (unsigned)br->tr[i].b, (unsigned)br->tr[i].dur);
  }
}

/* An access over the limit: was it the operating system that paused this
   program, and not the card?  (2026-12-26: a 40 ms "slow read" while the
   driver's slowest access was 32 us.) */
static int host_paused(isa8888_bridge *br, uint64_t dt) {
  if (!br->be.was_slow || br->be.was_slow(br->be.ctx))
    return 0;
  if (dt > br->stats.host_pause_max_us)
    br->stats.host_pause_max_us = (uint32_t)(dt > 0xFFFFFFFFu ? 0xFFFFFFFFu : dt);
  if (br->stats.host_pauses++ < 3)
    logf_(br, ISA8888_LOG_INFO,
          "the PC paused the emulator for %u us during a card access. The driver timed the access itself "
          "and it was fast, so the game goes on.", (unsigned)dt);
  return 1;
}

static void io_time(isa8888_bridge *br, uint64_t t0) {
  uint64_t dt = br->be.now_us(br->be.ctx) - t0;
  if (br->cfg.slow_stop_us && dt >= br->cfg.slow_stop_us && !br->dead && host_paused(br, dt))
    return;
  br->stats.io_us_total += dt;
  if (dt > br->stats.io_us_max)
    br->stats.io_us_max = (uint32_t)(dt > 0xFFFFFFFFu ? 0xFFFFFFFFu : dt);
  if (br->cfg.slow_stop_us && dt >= br->cfg.slow_stop_us && !br->dead) {
    /* 2026-12-13 (first session-ring run): after a slow card access nothing
       touches the card or the IT8888 again - no DSP reset, no finish, no
       config read (the 189 s stop's reset took 49 ms and its finish gate
       was slow too).  it8888ctl stops the same way.  The channel is left as
       it is; the host ring is filled with silence (host memory, no bus
       cycle) so a still-live card hears silence until the power-off. */
    logf_(br, ISA8888_LOG_ERROR,
          "a card port access took %u us (limit %u): the IT8888 or the card is not answering. "
          "No more card access, no DSP reset, no DDMA finish: the channel is left as it is "
          "and the game hears silence. Close DOSBox-X and power the PC off (at the wall, 30 s) "
          "before using the card again. The trace of the last accesses follows.",
          (unsigned)dt, (unsigned)br->cfg.slow_stop_us);
    br->dead = 1;
    br->r6_block = 1;
    if (br->ses.on && br->shadow && br->scratch && br->ses.len) {
      memset(br->scratch, 0x80, br->ses.len);
      if (br->be.dma_write(br->be.ctx, 0, br->scratch, br->ses.len) == 0)
        memcpy(br->shadow, br->scratch, br->ses.len);
    }
    if (br->be.stop_all)
      br->be.stop_all(br->be.ctx); /* the backend refuses every later call, close included */
    br->armed = 0;
    br->ses.on = 0;
    br->ses.xfer = 0;
    br->run.active = 0;
    br->gus_kick_pending = 0;
    br->stats.slow_stops++;
    tr_dump(br, "the slow access (the last entry)");
  }
}

/* Rule 6 bookkeeping: always for SB; for GUS only with gus_rule6_read. */
static int r6_track(const isa8888_bridge *br) {
  return br->cfg.card == ISA8888_CARD_SB ||
         (br->cfg.card == ISA8888_CARD_GUS && br->cfg.gus_rule6_read);
}

/* Send the queued writes in one backend call, in order. */
static void bq_flush(isa8888_bridge *br) {
  uint64_t t0;
  int rc;
  if (!br->bq_n)
    return;
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_batch(br->be.ctx, br->bq, br->bq_n);
  tr_add(br, 'B', br->bq_n, (uint32_t)rc, t0, br->be.now_us(br->be.ctx) - t0);
  if (r6_track(br))
    br->r6_wpend = 1;
  {
    uint64_t dt = br->be.now_us(br->be.ctx) - t0;
    br->stats.batch_us += dt;
  }
  io_time(br, t0);
  if (rc == 0) {
    br->stats.port_writes += br->bq_n;
    br->stats.batches++;
    br->stats.batch_ops += br->bq_n;
  } else {
    warn_once(br, 0x4000u, "GUS port batch failed: the writes in it may not have reached the card");
  }
  br->bq_n = 0;
}

static void bq_add(isa8888_bridge *br, uint16_t hp, uint8_t width, uint32_t v) {
  isa8888_port_op *o = &br->bq[br->bq_n++];
  o->port = hp;
  o->width = width;
  o->reserved = 0;
  o->value = v;
  if (br->bq_n >= ISA8888_BATCH_MAX)
    bq_flush(br);
}

static void batch_begin(isa8888_bridge *br) {
  br->batching = br->bq != NULL;
}

static void batch_end(isa8888_bridge *br) {
  if (br->batching)
    bq_flush(br);
  br->batching = 0;
}

static uint8_t raw_read(isa8888_bridge *br, uint16_t guest_port) {
  uint16_t hp;
  uint8_t v = 0xFF;
  uint64_t t0;
  int rc;
  if (br->dead || !map_port(br, guest_port, &hp))
    return 0xFF;
  if (br->batching)
    bq_flush(br); /* reads see every write queued before them */
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_read(br->be.ctx, hp, &v);
  if (rc == 0) {
    br->r6_wpend = 0;
    br->rw_pend = 0;
    br->snd_last_w = 0;
  }
  tr_add(br, br->guest_io ? 'R' : 'r', guest_port, rc == 0 ? v : 0xFFu, t0, br->be.now_us(br->be.ctx) - t0);
  io_time(br, t0);
  if (rc != 0)
    return 0xFF;
  br->stats.port_reads++;
  return v;
}

static void raw_write(isa8888_bridge *br, uint16_t guest_port, uint8_t val) {
  uint16_t hp;
  uint64_t t0;
  int rc, xfer;
  if (br->dead || !map_port(br, guest_port, &hp))
    return;
  xfer = br->cfg.card == ISA8888_CARD_SB && br->ses.on && br->ses.xfer && !br->ses.paused;
  if (br->batching) {
    bq_add(br, hp, 1, val);
    return;
  }
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_write(br->be.ctx, hp, val);
  br->snd_last_w = 1;
  if (r6_track(br))
    br->r6_wpend = 1; /* set even when the call failed: the cycle may have run */
  tr_add(br, br->guest_io ? 'W' : 'w', guest_port, val, t0, br->be.now_us(br->be.ctx) - t0);
  if (br->cfg.card == ISA8888_CARD_SB) {
    if ((uint16_t)(guest_port - br->cfg.base) == 4)
      br->sb_card_mix_idx = val;
    if (xfer) { /* the card is asking for data */
      br->stats.sb_writes_dma_all++;
      if (br->rw_pend)
        br->stats.sb_ww_dma++;
      br->rw_pend = 1;
      if (br->ses.exiting)
        br->stats.sb_exit_writes_dma++;
      else if (br->mix_restoring) {
        /* counted in sb_mix_restores (sb mixer restore=true) */
      } else if (br->guest_io) {
        br->stats.sb_guest_writes_dma++;
        if (!(guest_port >= 0x388u && guest_port <= 0x38Bu) && br->sb_gw_logged < 8) {
          br->sb_gw_logged++;
          logf_(br, ISA8888_LOG_INFO, "SB: the game wrote %03X = %02X while the card was in a transfer (%s; shown for the first 8)",
                (unsigned)guest_port, val, br->cfg.sb_read_after_write_dma ? "a read of base+0 follows" : "no read after it");
        }
      }
      else
        br->stats.sb_bridge_writes_dma++;
    }
  }
  io_time(br, t0);
  if (rc == 0)
    br->stats.port_writes++;
  /* read after write (2026-12-13): the tested protection, a read of base+0
     (real 8220h, OPL status) right after the write.  Since 2026-12-13 14:30
     for every card write while the session ring is armed, not only while
     the card is in a transfer: the Apogee games (Duke3D, ROTT) send D0h,
     D3h and DSP resets with the ring live, after a D0h (paused) and between
     transfers, and the tool's apogee= stages test exactly that pattern. */
  if (br->cfg.card == ISA8888_CARD_SB && !br->in_protect && !br->dead &&
      ((guest_port >= 0x388u && guest_port <= 0x38Bu && br->cfg.sb_opl_read_after_write) ||
       ((xfer || br->ses.on) && br->cfg.sb_read_after_write_dma))) {
    int g = br->guest_io;
    br->in_protect = 1;
    br->guest_io = 0;
    br->stats.sb_protect_reads++;
    if (xfer)
      br->stats.sb_protect_reads_dma++;
    (void)raw_read(br, br->cfg.base);
    br->guest_io = g;
    br->in_protect = 0;
  }
}

/* One 16-bit cycle (NE2000 data port).  Without backend 16-bit support, two
   byte accesses, low first. */
static uint16_t raw_read16(isa8888_bridge *br, uint16_t guest_port) {
  uint16_t hp, v = 0xFFFF;
  uint64_t t0;
  int rc;
  if (br->dead || !map_port(br, guest_port, &hp) || !map_port(br, (uint16_t)(guest_port + 1u), NULL))
    return 0xFFFF;
  if (!br->be.port_read16)
    return (uint16_t)(raw_read(br, guest_port) | ((uint16_t)raw_read(br, (uint16_t)(guest_port + 1u)) << 8));
  if (br->batching)
    bq_flush(br);
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_read16(br->be.ctx, hp, &v);
  if (rc == 0) {
    br->r6_wpend = 0;
    br->rw_pend = 0;
  }
  tr_add(br, br->guest_io ? 'R' : 'r', guest_port | 0x10000u, rc == 0 ? v : 0xFFFFu, t0, br->be.now_us(br->be.ctx) - t0);
  io_time(br, t0);
  if (rc != 0)
    return 0xFFFF;
  br->stats.port_reads++;
  return v;
}

static void raw_write16(isa8888_bridge *br, uint16_t guest_port, uint16_t val) {
  uint16_t hp;
  uint64_t t0;
  int rc;
  if (br->dead || !map_port(br, guest_port, &hp) || !map_port(br, (uint16_t)(guest_port + 1u), NULL))
    return;
  if (!br->be.port_write16 || br->batching) {
    raw_write(br, guest_port, (uint8_t)val);
    raw_write(br, (uint16_t)(guest_port + 1u), (uint8_t)(val >> 8));
    return;
  }
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_write16(br->be.ctx, hp, val);
  if (r6_track(br))
    br->r6_wpend = 1;
  tr_add(br, br->guest_io ? 'W' : 'w', guest_port | 0x10000u, val, t0, br->be.now_us(br->be.ctx) - t0);
  io_time(br, t0);
  if (rc == 0)
    br->stats.port_writes++;
}

static void irq_raise(isa8888_bridge *br) {
  if (br->cfg.irq < 0 || !br->host.raise_irq)
    return;
  tr_add(br, 'I', (uint32_t)br->cfg.irq, br->stats.irqs_raised + 1u, br->be.now_us(br->be.ctx), 0);
  br->stats.irqs_raised++;
  br->host.raise_irq(br->host.ctx, (unsigned)br->cfg.irq);
}

static void irq_lower(isa8888_bridge *br) {
  if (br->cfg.irq < 0 || !br->host.lower_irq)
    return;
  br->host.lower_irq(br->host.ctx, (unsigned)br->cfg.irq);
}

/* Rule 6 (2026-12-12, it8888ctl port-cfg-probe, boots 17:27-18:30): in SB
   mode a config cycle or DDMA-window access must never be the next bus cycle
   after a card write.  Write to 22Ch then config: 3 of 3 wedged the IT8888 and
   the IT8893 (root port non-fatal error; 100 ms of waiting did not clear it);
   write, one card read, then config: 12 of 12 clean.  So before every DDMA
   IOCTL (arm, ring arm, finish: each makes the driver do a config read and
   window writes) and when the bridge lets go of the card, a pending write is
   followed by one timed read of base+0Ch (DSP write-buffer status: no side
   effect in the PicoGUS v4.1.1 firmware; base+0Eh would acknowledge the
   guest's 8-bit IRQ).  A failed or slow guard read (slow stop limit, or 20 ms
   when that is 0) blocks every later DDMA IOCTL: the bridge goes dead with the
   channel as it is, and the log says to reboot.  GUS mode is unchanged.
   Returns 0 when the IOCTL may go ahead. */
static int r6_guard(isa8888_bridge *br, const char *why) {
  uint16_t hp;
  uint8_t v = 0xFF;
  uint64_t t0, dt, lim;
  int rc, gus;
  uint16_t gport;
#ifdef ISA8888_NO_RULE6 /* tests only: show the wedge model catches the old bridge */
  return 0;
#endif
  if (!r6_track(br))
    return 0;
  /* GUS (gus_rule6_read): base+6, IRQ status, the port the status poll reads
     every tick; never 3x5 (reg 41h/8Fh reads acknowledge IRQs).  No wait. */
  gus = br->cfg.card == ISA8888_CARD_GUS;
  gport = (uint16_t)(br->cfg.base + (gus ? 0x06 : 0x0C));
  if (br->r6_block)
    return -1;
  if (br->batching)
    bq_flush(br);
  if (!br->r6_wpend)
    return 0;
  if (!map_port(br, gport, &hp)) {
    br->r6_block = 1;
    br->stats.sb_guard_blocks++;
    logf_(br, ISA8888_LOG_ERROR, "rule 6: base+%02Xh is not mapped, so no guard read is "
          "possible before %s: no more DDMA calls (reboot before using the card again)",
          (unsigned)(gport - br->cfg.base), why);
    br->dead = 1;
    return -1;
  }
  lim = br->cfg.slow_stop_us ? br->cfg.slow_stop_us : 20000u;
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_read(br->be.ctx, hp, &v);
  dt = br->be.now_us(br->be.ctx) - t0;
  tr_add(br, 'g', (uint32_t)gport, v, t0, dt);
  if (gus)
    br->stats.gus_guard_reads++;
  else
    br->stats.sb_guard_reads++;
  if (rc == 0 && dt >= lim && host_paused(br, dt)) {
    lim = 0xFFFFFFFFu;
  } else {
    br->stats.io_us_total += dt;
    if (dt > br->stats.io_us_max)
      br->stats.io_us_max = (uint32_t)(dt > 0xFFFFFFFFu ? 0xFFFFFFFFu : dt);
  }
  if (rc != 0 || dt >= lim) {
    br->r6_block = 1;
    br->stats.sb_guard_blocks++;
    logf_(br, ISA8888_LOG_ERROR, "rule 6: the guard read of %04X before %s %s (%u us): "
          "no more DDMA calls and no more card access; the channel is left as it is. "
          "Close DOSBox-X and power the PC off before using the card again.",
          hp, why, rc ? "failed" : "was slow", (unsigned)dt);
    br->run.active = 0;
    br->dead = 1;
    return -1;
  }
  br->r6_wpend = 0;
  if (gus)
    return 0; /* no off-bus wait in GUS mode (see gus_rule6_read) */
  {
    uint32_t gap = br->cfg.sb_guard_gap_us == ISA8888_SB_GUARD_GAP_NONE ? 0u
                 : br->cfg.sb_guard_gap_us ? br->cfg.sb_guard_gap_us : 10000u;
    uint64_t until = t0 + dt + gap;
    if (gap) {
      if (gap >= 3000u && br->be.sleep_ms)
        br->be.sleep_ms(br->be.ctx, (gap - 1000u) / 1000u);
      if (br->be.spin_us) {
        uint64_t now = br->be.now_us(br->be.ctx);
        if (now < until)
          br->be.spin_us(br->be.ctx, (uint32_t)(until - now));
      } else {
        while (br->be.now_us(br->be.ctx) < until) {
        }
      }
      br->stats.sb_guard_wait_us += gap;
    }
  }
  return 0;
}

/* Rule 2 + 4: tear the channel down, go dead if the bridge vanished. */
static void ddma_finish(isa8888_bridge *br) {
  int gone = 0;
  if (!br->armed)
    return;
  /* Session ring: the only finish is the exit one (ses_exit, emergency). */
  if (br->ses.on && !br->ses.exiting) {
    br->stats.sb_ring_ddma_late++;
    warn_once(br, 0x8000u, "SB ring: a finish was asked for mid-session and refused (bug: "
              "only the exit may finish the session ring)");
    return;
  }
  /* Rule 2 before rule 6: no guard read between a block end and its finish.
     2026-12-12 19:51 (sb-step-test 4): the only finish ever preceded by a card
     read froze; about 40 with none in between were clean.  The backend's
     finish gate (one timed raw config read; FINISH only if it is fast) stays. */
  if (br->r6_block) {
    br->armed = 0; /* not ours any more; the backend watchdog will not touch it either */
    return;
  }
  br->armed = 0;
  br->stats.ddma_finishes++;
  tr_add(br, 'F', 0, 0, br->be.now_us(br->be.ctx), 0);
  if (br->be.ddma_finish(br->be.ctx, &gone) == 0 && !gone)
    br->r6_wpend = 0; /* config cycles answered since the last write */
  else {
    br->dead = 1;
    logf_(br, ISA8888_LOG_ERROR,
          "IT8888 is not responding after ddma-finish. The bridge is now "
          "disabled; do not touch the IT8888 and reboot before any more DDMA.");
  }
}

static int ddma_arm(isa8888_bridge *br, const uint8_t *data, uint32_t n,
                    uint64_t deadline_us) {
  if (br->dead || !br->dma_ok || n == 0 || n > br->buf_size)
    return -1;
  if (br->ses.on) { /* session ring: no arm after the session arm */
    br->stats.sb_ring_ddma_late++;
    return -1;
  }
  if (br->armed)
    ddma_finish(br);
  if (br->dead)
    return -1;
  if (br->be.dma_write(br->be.ctx, 0, data, n) != 0) {
    logf_(br, ISA8888_LOG_ERROR, "host DMA buffer write of %u bytes failed",
          (unsigned)n);
    return -1;
  }
  memcpy(br->shadow, data, n);
  if (r6_guard(br, "ddma-arm") != 0)
    return -1;
  tr_add(br, 'A', 0, n, br->be.now_us(br->be.ctx), 0);
  if (br->be.ddma_arm_start(br->be.ctx, (unsigned)br->cfg.dma, n,
                            deadline_us) != 0) {
    logf_(br, ISA8888_LOG_ERROR, "ddma arm/start failed (ch %d, %u bytes)",
          br->cfg.dma, (unsigned)n);
    return -1;
  }
  br->armed = 1;
  br->stats.ddma_arms++;
  br->stats.dma_bytes += n;
  return 0;
}

/* Is the emulated channel usable for a RAM->ISA transfer? */
static int dma_state_ok(isa8888_bridge *br, const isa8888_dma_state *st) {
  if (st->is16 && br->cfg.dma16 < 0) {
    warn_once(br, WARN_DMA16, "16-bit DMA channels are not supported yet");
    return 0;
  }
  if (st->dir != 2 || st->decrement) {
    warn_once(br, WARN_DIR,
              "guest programmed the 8237 for something other than an "
              "incrementing memory->device transfer; not armed");
    return 0;
  }
  return 1;
}

/* The guest's channel: the session ring's transfer may use the 16-bit one. */
static unsigned ses_gch(const isa8888_bridge *br) {
  return br->ses.on && br->ses.gch ? br->ses.gch : (unsigned)br->cfg.dma;
}

/* The card's channel that the session ring is armed on, or will be. */
static unsigned ses_cch(const isa8888_bridge *br) {
  return br->card_ch ? br->card_ch : (unsigned)br->cfg.dma;
}

/* Advance the emulated 8237 the way the real one would have moved. */
static void dma_advance(isa8888_bridge *br, uint32_t bytes) {
  isa8888_dma_state st;
  if (br->cfg.dma < 0 || bytes == 0)
    return;
  if (br->host.dma_get(br->host.ctx, ses_gch(br), &st) != 0)
    return;
  if (st.masked)
    return;
  if (st.is16)
    bytes /= 2u; /* words; ses_account passes whole ones */
  while (bytes) {
    uint32_t rem = (uint32_t)st.cur_count + 1u;
    uint32_t step = bytes < rem ? bytes : rem;
    st.cur_addr = (uint16_t)(st.cur_addr + step);
    bytes -= step;
    if (step == rem) {
      st.tc = 1;
      if (st.autoinit) {
        st.cur_addr = st.base_addr;
        st.cur_count = st.base_count;
      } else {
        st.cur_count = 0xFFFF;
        st.masked = 1; /* a real 8237 masks the channel at TC */
        break;
      }
    } else {
      st.cur_count = (uint16_t)(st.cur_count - step);
    }
  }
  br->host.dma_set(br->host.ctx, ses_gch(br), &st);
}

/* --------------------------------------------------------- stream mapping */

static void map_from_state(stream_map *m, const isa8888_dma_state *st) {
  const unsigned sh = st->is16 ? 1u : 0u; /* the second 8237 counts words */
  m->page_base = st->page_base;
  m->page_len = 0x10000u << sh;
  m->start_addr = (uint32_t)st->cur_addr << sh;
  m->rem0 = ((uint32_t)st->cur_count + 1u) << sh;
  m->base_addr = (uint32_t)st->base_addr << sh;
  m->base_len = ((uint32_t)st->base_count + 1u) << sh;
  m->autoinit = st->autoinit;
}

/* Read n bytes of what the 8237 would deliver, starting s bytes from the
   position the map was taken at.  Past the end of a non-auto-init transfer
   the stream is 8-bit silence. */
static void stream_read(isa8888_bridge *br, const stream_map *m, uint32_t s,
                        uint8_t *dst, uint32_t n) {
  while (n) {
    uint32_t addr, chunk;
    if (s < m->rem0) {
      addr = (m->start_addr + s) & (m->page_len - 1u);
      chunk = m->rem0 - s;
    } else if (m->autoinit) {
      uint32_t t = (s - m->rem0) % m->base_len;
      addr = (m->base_addr + t) & (m->page_len - 1u);
      chunk = m->base_len - t;
    } else {
      memset(dst, 0x80, n);
      return;
    }
    if (chunk > n)
      chunk = n;
    if (chunk > m->page_len - addr) /* the 8237 wraps inside its page */
      chunk = m->page_len - addr;
    br->host.mem_read(br->host.ctx, m->page_base + addr, dst, chunk);
    dst += chunk;
    s += chunk;
    n -= chunk;
  }
}

/* -------------------------------------------------------------------- GUS */

#define GUS_MIX 0x000
#define GUS_IRQSTAT 0x006
#define GUS_IRQDMA 0x00B /* IRQ latch if mixctl bit 6, else DMA latch */
/* the GF1 layout shared with it8888ctl and it8dos: isa8888_gf1.h */
#define GUS_REGSEL ISA8888_GF1_REGSEL
#define GUS_DATALO ISA8888_GF1_DATALO
#define GUS_DATAHI ISA8888_GF1_DATAHI
#define GUS_DRAM ISA8888_GF1_DRAMIO
#define GUS_REG_DMAADDR ISA8888_GF1_REG_DMA_ADDR
#define GUS_REG_DRAMLO ISA8888_GF1_REG_DRAM_LO
#define GUS_REG_DRAMHI ISA8888_GF1_REG_DRAM_HI
#define GUS_REG_DMACTRL ISA8888_GF1_REG_DMA_CTRL
#define GUS_REG_RESET ISA8888_GF1_REG_RESET

static void gus_update_irq(isa8888_bridge *br, uint8_t status) {
  uint8_t level = (br->gus_mixctl & 0x08) ? status : 0;
  /* The GF1 fires once, then again only after the guest's handler has run
     (2x6, 8Fh, 41h read or 45h write) and something is still or again
     pending.  The bridge only sees the status every poll, so it cannot see
     the status drop to 0 between two events: a guest service is the cue. */
  int again = br->gus_serviced;
  if (br->irq_line == 1 && again) {
    /* the looks come every 0.2 ms: the handler may still be at it */
    again = br->gus_serviced > 4;
    if (!again)
      br->gus_serviced++;
  }
  if ((level & (uint8_t)~br->gus_irq_level) || (level && again)) {
    br->gus_serviced = 0;
    irq_raise(br);
    if (br->cfg.gus_irq_trace)
      logf_(br, ISA8888_LOG_STATS, "GUS IRQ raise: status %02X (was %02X)", level, br->gus_irq_level);
  } else if (!level && br->gus_irq_level) {
    irq_lower(br);
    if (br->cfg.gus_irq_trace)
      logf_(br, ISA8888_LOG_STATS, "GUS IRQ lower (was %02X)", br->gus_irq_level);
  }
  br->gus_irq_level = level;
}

/*
 * Rule: bit 0 of GF1 reg 41h (start DMA) reaches the card ONLY right after a
 * successful DDMA arm + start (gus_run_transfer).  A kicked GF1 raises DREQ;
 * a DREQ with no armed IT8888 channel is the 2026-12-01 channel-0 freeze
 * family.  Every other path sends the value with bit 0 cleared and hands the
 * guest a terminal count from the latches so it does not wait forever.
 */
/* Write GF1 reg 41h without disturbing the guest's register selection. */
static void gus_write_41(isa8888_bridge *br, uint8_t v) {
  uint16_t sel = (uint16_t)(br->cfg.base + GUS_REGSEL);
  if (br->gus_reg != GUS_REG_DMACTRL)
    raw_write(br, sel, GUS_REG_DMACTRL);
  raw_write(br, (uint16_t)(br->cfg.base + GUS_DATAHI), v);
  br->card41 = v;
  if (br->gus_reg != GUS_REG_DMACTRL)
    raw_write(br, sel, br->gus_reg);
}

static void gus_skip_flush(isa8888_bridge *br) {
  if (br->skip_why && br->skip_repeats)
    logf_(br, ISA8888_LOG_WARN, "GUS DMA not started (%s): %u more times",
          br->skip_why, (unsigned)br->skip_repeats);
  br->skip_repeats = 0;
}

static void gus_skip(isa8888_bridge *br, uint8_t val, const char *why) {
  br->gus_kick_pending = 0;
  gus_write_41(br, (uint8_t)(val & ~0x01));
  br->stats.gus_skips++;
  /* Log a reason once; repeats (thousands after the upload limit) are only
     counted, and the count is logged when the reason changes and at the end. */
  if (why == br->skip_why) {
    br->skip_repeats++;
  } else {
    gus_skip_flush(br);
    br->skip_why = why;
    logf_(br, ISA8888_LOG_WARN,
          "GUS DMA %02X not started (%s): sent %02X, guest gets TC without data "
          "(repeats are counted, not logged)",
          val, why, (unsigned)(val & ~0x01));
  }
  br->gus_tc_latch = 1;
  if (val & 0x20) {
    br->gus_irq_latch = 1;
    gus_update_irq(br, (uint8_t)(br->gus_irq_level | 0x80));
  }
}

/*
 * gus upload = pio: the DMA upload is done by the CPU, one byte at a time,
 * the way gus-known-good-selftest-safe writes DRAM (address per byte: the
 * set-once-and-stream path gave ramp garbage over this bridge).  No DDMA arm,
 * and bit 0 of reg 41h never reaches the card.  The GF1's DMA data transforms
 * are applied here: bit 7 inverts the MSB of every byte, or with bit 6
 * (16-bit data) of every high (odd) byte.
 */
static void dram_invalidate(isa8888_bridge *br, uint32_t a) {
  if (br->dram_valid)
    br->dram_valid[(a & 0xFFFFFu) >> 3] &= (uint8_t)~(1u << (a & 7));
}

/*
 * GUS DRAM read check (2026-12-12).  ROTT stops with "Not enough Ultrasound
 * memory available for GUSWAVE" on the card but not in DOSBox-X's own GUS,
 * after the same 1,040,081 bytes of patch uploads; Duke 3D's music goes wrong
 * part way through on the card.  The GUS SDK's DRAM allocator (gf1mem) uses
 * gf1_peek/gf1_poke, so if a peek through the bridge does not return what was
 * put there, both would follow.  Remember every guest poke and every upload,
 * compare each guest peek (3x7 read) with it, and log what differs.  Only an
 * 8-bit DMA channel is supported, so the 42h address is simply r42 << 4.
 */
#define GV_LOG_MAX 40u      /* 256K-boundary (sizing) lines */
#define GV_BAD_LOG_MAX 200u /* mismatch lines: their own budget (the 06:35 run used
                               all 200 shared lines on sizing and logged none) */
static uint32_t gus_peek_addr(const isa8888_bridge *br) {
  return (((((uint32_t)br->gus_r44 >> 8) & 0x0Fu) << 16) | br->gus_r43) & 0xFFFFFu;
}

static void gv_upload(isa8888_bridge *br, uint8_t kick, uint32_t n, int landed) {
  uint32_t addr = ((uint32_t)br->gus_r42 << 4) & 0xFFFFFu, i;
  if (!br->gv)
    return;
  br->gv_up_addr = addr;
  br->gv_up_n = n;
  for (i = 0; i < n; ++i) {
    uint32_t a = (addr + i) & 0xFFFFFu;
    uint8_t v = br->scratch[i];
    if (kick & 0x80) {
      if (!(kick & 0x40) || (i & 1))
        v ^= 0x80;
    }
    if (landed) {
      br->gv[a] = v;
      br->gv_valid[a >> 3] |= (uint8_t)(1u << (a & 7));
      br->gv_dma[a >> 3] |= (uint8_t)(1u << (a & 7));
    } else {
      br->gv_valid[a >> 3] &= (uint8_t)~(1u << (a & 7));
    }
  }
}

static void gv_poke(isa8888_bridge *br, uint8_t v) {
  uint32_t a = gus_peek_addr(br);
  if (!br->gv)
    return;
  br->gv[a] = v;
  br->gv_valid[a >> 3] |= (uint8_t)(1u << (a & 7));
  br->gv_dma[a >> 3] &= (uint8_t)~(1u << (a & 7));
  br->stats.dram_pokes++;
  if ((a & 0x3FFFFu) == 0 && br->gv_logged < GV_LOG_MAX) {
    br->gv_logged++;
    logf_(br, ISA8888_LOG_STATS, "GUS DRAM poke %05X = %02X (a 256K boundary: memory sizing?)", a, v);
  }
}

static void gv_peek(isa8888_bridge *br, uint8_t v) {
  uint32_t a = gus_peek_addr(br);
  int known;
  if (!br->gv)
    return;
  br->stats.dram_reads++;
  known = (br->gv_valid[a >> 3] >> (a & 7)) & 1;
  if (known)
    br->stats.dram_reads_known++;
  if (known && v != br->gv[a]) {
    br->stats.dram_read_mismatches++;
    if (br->gv_bad_logged < GV_BAD_LOG_MAX) {
      br->gv_bad_logged++;
      logf_(br, ISA8888_LOG_WARN,
            "GUS DRAM read %05X: card gave %02X, guest put %02X there by %s "
            "(%u uploads so far, the last to %05X-%05X)",
            a, v, br->gv[a], ((br->gv_dma[a >> 3] >> (a & 7)) & 1) ? "upload" : "poke",
            (unsigned)br->gus_uploads, (unsigned)br->gv_up_addr,
            (unsigned)((br->gv_up_addr + br->gv_up_n - 1u) & 0xFFFFFu));
    }
  } else if ((a & 0x3FFFFu) == 0 && br->gv_logged < GV_LOG_MAX) {
    br->gv_logged++;
    logf_(br, ISA8888_LOG_STATS, "GUS DRAM peek %05X -> %02X%s", a, v,
          known ? " (as put there)" : " (never written)");
  }
}

/* Bytes *pos to n of the upload in scratch, for as long as `slice` us
   (0 = all of them), then the guest's registers as they were.  Adds the bytes
   that were not on the card yet to *done. */
static void gus_pio_part(isa8888_bridge *br, uint8_t kick, uint32_t addr, uint32_t *pos, uint32_t n,
                         uint32_t slice, uint32_t *done, uint8_t range[2]) {
  uint16_t base = br->cfg.base;
  uint16_t sel = (uint16_t)(base + GUS_REGSEL);
  uint16_t lo = (uint16_t)(base + GUS_DATALO), hi = (uint16_t)(base + GUS_DATAHI);
  uint32_t i, written = 0;
  uint64_t t0 = br->be.now_us(br->be.ctx);
  int cur_bank = -1, sel43 = 0, word = br->cfg.gus_pio_word && br->be.port_write16;
  int dword = br->cfg.gus_pio_dword && br->be.port_write32;
  uint8_t want41 = (uint8_t)(kick & ~0x01);

  batch_begin(br);
  for (i = *pos; i < n; ++i) {
    uint8_t v = br->scratch[i];
    uint32_t a = (addr + i) & 0xFFFFFu;
    if (slice && (written & 1u) == 0 && br->be.now_us(br->be.ctx) - t0 >= slice)
      break;
    if (kick & 0x80) {
      if (!(kick & 0x40) || (i & 1))
        v ^= 0x80;
    }
    /* Skip what the card already holds: our own earlier writes, never
       invalidated by a guest poke or a GF1 reset since. */
    if (v < range[0]) range[0] = v;
    if (v > range[1]) range[1] = v;
    if (!br->cfg.gus_pio_noskip && (br->dram_valid[a >> 3] & (1u << (a & 7))) &&
        br->dram_shadow[a] == v)
      continue;
    if ((int)(a >> 16) != cur_bank) {
      raw_write(br, sel, GUS_REG_DRAMHI);
      raw_write(br, lo, 0x00);
      raw_write(br, hi, (uint8_t)(a >> 16));
      cur_bank = (int)(a >> 16);
      sel43 = 0;
    }
    if (!sel43) {
      raw_write(br, sel, GUS_REG_DRAMLO);
      sel43 = 1;
    }
    /* The GF1 (and PicoGUS, which follows DOSBox's GUS) only executes a
       16-bit register write on the high byte (base+105h) or on a word write
       to base+104h; a byte write to 104h alone just latches.  So: one word
       write when the backend has it and `gus pio word` is on, else 104h+105h. */
    if (dword) {
      /* 104h addr lo, 105h addr hi (executes 43h), 106h filler, 107h data */
      uint32_t dv = (a & 0xFFFFu) | ((uint32_t)v << 24);
      uint16_t hp;
      if (br->batching && !br->dead && map_port(br, lo, &hp)) {
        bq_add(br, hp, 4, dv);
      } else if (!br->dead && map_port(br, lo, &hp)) {
        uint64_t tw = br->be.now_us(br->be.ctx);
        int rc = br->be.port_write32(br->be.ctx, hp, dv);
        if (r6_track(br))
          br->r6_wpend = 1;
        io_time(br, tw);
        if (rc == 0)
          br->stats.port_writes++;
      }
    } else if (word) {
      uint16_t hp;
      if (br->batching && !br->dead && map_port(br, lo, &hp)) {
        bq_add(br, hp, 2, (uint16_t)(a & 0xFFFFu));
      } else if (!br->dead && map_port(br, lo, &hp)) {
        uint64_t tw = br->be.now_us(br->be.ctx);
        int rc = br->be.port_write16(br->be.ctx, hp, (uint16_t)(a & 0xFFFFu));
        if (r6_track(br))
          br->r6_wpend = 1;
        io_time(br, tw);
        if (rc == 0)
          br->stats.port_writes++;
      }
    } else {
      raw_write(br, lo, (uint8_t)a);
      raw_write(br, hi, (uint8_t)(a >> 8));
    }
    if (!dword)
      raw_write(br, (uint16_t)(base + GUS_DRAM), v);
    br->dram_shadow[a] = v;
    br->dram_valid[a >> 3] |= (uint8_t)(1u << (a & 7));
    written++;
    if (br->dead) {
      br->bq_n = 0;
      br->batching = 0;
      return;
    }
  }
  *pos = i;
  /* gus pio verify: read a few bytes of a small upload back from the card
     (address per byte, as written) and compare with what was sent. */
  if (br->cfg.gus_pio_verify && i == n && n && n <= 512u && !br->dead) {
    uint32_t idx[3], k;
    idx[0] = 0; idx[1] = n / 2u; idx[2] = n - 1u;
    for (k = 0; k < 3; ++k) {
      uint32_t a = (addr + idx[k]) & 0xFFFFFu;
      uint8_t want = br->scratch[idx[k]], got;
      if ((kick & 0x80) && (!(kick & 0x40) || (idx[k] & 1)))
        want ^= 0x80;
      raw_write(br, sel, GUS_REG_DRAMHI);
      raw_write(br, lo, 0x00);
      raw_write(br, hi, (uint8_t)(a >> 16));
      raw_write(br, sel, GUS_REG_DRAMLO);
      raw_write(br, lo, (uint8_t)a);
      raw_write(br, hi, (uint8_t)(a >> 8));
      got = raw_read(br, (uint16_t)(base + GUS_DRAM));
      if (got != want) {
        br->stats.pio_verify_bad++;
        logf_(br, ISA8888_LOG_WARN,
              "GUS PIO #%u verify: DRAM %05X holds %02X, expected %02X (%s)",
              (unsigned)br->gus_uploads, (unsigned)a, got, want,
              written ? "after writing" : "skipped as unchanged");
      }
    }
    cur_bank = 0; /* the address regs moved: restore them below */
  }  /* Give the guest back what it had: 43h/44h address (only if we moved it),
     41h minus the start bit (only if the card holds something else), then
     its own register selection. */
  if (cur_bank >= 0) {
    raw_write(br, sel, GUS_REG_DRAMLO);
    raw_write(br, lo, (uint8_t)br->gus_r43);
    raw_write(br, hi, (uint8_t)(br->gus_r43 >> 8));
    raw_write(br, sel, GUS_REG_DRAMHI);
    raw_write(br, lo, (uint8_t)br->gus_r44);
    raw_write(br, hi, (uint8_t)(br->gus_r44 >> 8));
  }
  if (br->card41 != want41) {
    raw_write(br, sel, GUS_REG_DMACTRL);
    raw_write(br, hi, want41);
    br->card41 = want41;
    cur_bank = 0;
  }
  if (cur_bank >= 0)
    raw_write(br, sel, br->gus_reg);
  batch_end(br);
  *done += written;
}

/* The guest's side, once all bytes are there. */
static void gus_pio_end(isa8888_bridge *br, uint8_t kick, uint32_t n, uint32_t written, int advance) {
  br->stats.pio_uploads++;
  br->stats.pio_bytes += n;
  br->stats.pio_written += written;
  gv_upload(br, kick, n, 1);
  if (advance)
    dma_advance(br, n);
  br->gus_tc_latch = 1;
  if (kick & 0x20) {
    br->gus_irq_latch = 1;
    gus_update_irq(br, (uint8_t)(br->gus_irq_level | 0x80));
  }
}

static void gus_pio_upload(isa8888_bridge *br, uint8_t kick, uint32_t n,
                           uint32_t guest_phys) {
  uint32_t addr = ((uint32_t)br->gus_r42 << 4) & 0xFFFFFu, pos = 0, written = 0;
  uint64_t t0 = br->be.now_us(br->be.ctx), w0 = br->stats.port_writes;
  uint8_t range[2] = {0xFF, 0x00};

  if (n > 4096u) /* a patch load: the emulator stops for a while, say so */
    logf_(br, ISA8888_LOG_INFO,
          "GUS PIO #%u: large upload, %u bytes to DRAM %05X (%s data), writing...",
          (unsigned)br->gus_uploads, (unsigned)n, (unsigned)addr,
          (kick & 0x40) ? "16-bit" : "8-bit");
  gus_pio_part(br, kick, addr, &pos, n, 0, &written, range);
  if (br->dead)
    return;
  if (n > 4096u)
    logf_(br, ISA8888_LOG_INFO, "GUS PIO #%u: large upload done, %u of %u bytes written in %u ms",
          (unsigned)br->gus_uploads, (unsigned)written, (unsigned)n,
          (unsigned)((br->be.now_us(br->be.ctx) - t0) / 1000u));
  logf_(br, ISA8888_LOG_STATS,
        "GUS PIO #%u: %u bytes from guest %05X to DRAM %05X, kick %02X: %u changed, "
        "%u port writes, %u us, data %02X-%02X",
        (unsigned)br->gus_uploads, (unsigned)n, (unsigned)guest_phys, (unsigned)addr,
        kick, (unsigned)written, (unsigned)(br->stats.port_writes - w0),
        (unsigned)(br->be.now_us(br->be.ctx) - t0), range[0], range[1]);
  gus_pio_end(br, kick, n, written, 1);
}
/*
 * The proven sequence from it8888ctl gus-ddma-wav-stream, run to completion on
 * the emulator thread so nothing else reaches the bridge while the transfer
 * is in flight:
 *   copy guest RAM -> host buffer, arm + start, kick the GF1, stay off the
 *   bus for the expected transfer time, poll GF1 reg 41h bit 6, finish.
 */
/* After one failed DDMA upload the rest of the session uploads by PIO: a
   second try could find the IT8888 in the same state, and it only takes a
   few timed-out accesses to hang the PC. */
static void gus_ddma_give_up(isa8888_bridge *br, const char *why) {
  if (!br->cfg.gus_upload_ddma)
    return;
  br->cfg.gus_upload_ddma = 0;
  br->stats.ddma_fallbacks++;
  logf_(br, ISA8888_LOG_ERROR,
        "GUS DMA uploads stopped (%s): PIO uploads from now on.", why);
}

#define ISA8888_DDMA_COMMIT_UPLOADS 32u

static void gus_xfer_wait(void *arg);
static void gus_start(isa8888_bridge *br, uint8_t kick, uint32_t n, const isa8888_dma_state *st);
static void gus_xfer_end(isa8888_bridge *br);

static void gus_run_transfer(isa8888_bridge *br, uint8_t kick) {
  isa8888_dma_state st;
  stream_map map;
  uint32_t n;

  br->gus_kick_pending = 0;
  if (br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma, &st) != 0) {
    gus_skip(br, kick, "cannot read the emulated 8237");
    return;
  }
  if (!dma_state_ok(br, &st)) {
    gus_skip(br, kick, "8237 not set up for memory->card");
    return;
  }
  if (br->cfg.dma_max_uploads && br->gus_uploads >= br->cfg.dma_max_uploads) {
    gus_skip(br, kick, "upload limit reached (gus dma max uploads)");
    return;
  }
  n = (uint32_t)st.cur_count + 1u;
  if (n > br->buf_size)
    n = br->buf_size;
  map_from_state(&map, &st);
  map.autoinit = 0;
  stream_read(br, &map, 0, br->scratch, n);
  if (!br->cfg.gus_upload_ddma || n <= br->cfg.gus_pio_max || (br->be.dma_busy && br->be.dma_busy(br->be.ctx))) {
    br->gus_uploads++;
    if (br->cfg.gus_pio_slice_us && n > br->cfg.gus_pio_max) {
      br->df_on = br->df_pio = 1;
      br->df_kick = kick;
      br->df_n = n;
      br->df_addr = ((uint32_t)br->gus_r42 << 4) & 0xFFFFFu;
      br->df_pos = br->df_written = 0;
      br->df_next = 0;
      br->df_t = br->be.now_us(br->be.ctx);
      br->df_st = st;
      return; /* isa8888_tick goes on with it */
    }
    gus_pio_upload(br, kick, n, st.page_base + st.cur_addr);
    return;
  }
  if (br->cfg.gus_async && br->host.job_start && br->be.arm_ready && !br->be.arm_ready(br->be.ctx)) {
    br->df_on = 1;
    br->df_kick = kick;
    br->df_n = n;
    br->df_addr = ((uint32_t)br->gus_r42 << 4) & 0xFFFFFu;
    br->df_t = br->be.now_us(br->be.ctx);
    br->df_st = st;
    br->stats.gus_deferred++;
    return; /* isa8888_tick starts it */
  }
  gus_start(br, kick, n, &st);
}

/* gus_pio_slice_us: the next slice, or with `wait` all that is left. */
static void gus_pio_next(isa8888_bridge *br, int wait) {
  isa8888_dma_state st;
  uint8_t range[2] = {0xFF, 0x00};
  uint64_t t = br->be.now_us(br->be.ctx);
  if (!wait && (br->gus_lo_pending || t < br->df_next))
    return; /* gus_lo_pending: not between the two halves of a 16-bit register write */
  if (!br->dead)
    gus_pio_part(br, br->df_kick, br->df_addr, &br->df_pos, br->df_n, wait ? 0 : br->cfg.gus_pio_slice_us,
                 &br->df_written, range);
  if (br->df_pos < br->df_n && !br->dead) {
    uint64_t e = br->be.now_us(br->be.ctx);
    br->df_next = e + (e - t);
    return;
  }
  br->df_on = br->df_pio = 0;
  if (br->dead)
    return;
  br->stats.pio_sliced++;
  /* as in gus_xfer_end: not if the guest has set up its next transfer already */
  gus_pio_end(br, br->df_kick, br->df_n, br->df_written,
              br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma, &st) == 0 && st.page_base == br->df_st.page_base &&
              st.base_addr == br->df_st.base_addr && st.base_count == br->df_st.base_count);
}

/* Starts the upload that waits, if there is one and its turn has come; with
   `wait` it starts in any case, and the arm waits for the turn. */
static void gus_deferred_start(isa8888_bridge *br, int wait) {
  uint64_t dt;
  if (!br->df_on)
    return;
  if (br->df_pio) {
    gus_pio_next(br, wait);
    return;
  }
  if (!wait) {
    /* not between the two halves of a 16-bit register write */
    if (br->gus_lo_pending || !br->be.arm_ready(br->be.ctx))
      return;
  } else {
    br->stats.gus_deferred_joins++;
  }
  br->df_on = 0;
  if (br->dead)
    return;
  if (wait && br->be.arm_stuck && br->be.arm_stuck(br->be.ctx)) {
    br->gus_uploads++;
    gus_pio_upload(br, br->df_kick, br->df_n, br->df_st.page_base + br->df_st.cur_addr);
  } else {
    gus_start(br, br->df_kick, br->df_n, &br->df_st); /* with `wait` the arm in it waits too */
  }
  dt = br->be.now_us(br->be.ctx) - br->df_t;
  br->stats.gus_deferred_us += dt;
  if (dt > br->stats.gus_deferred_max_us)
    br->stats.gus_deferred_max_us = (uint32_t)dt;
}

/* The upload of n bytes in scratch, from the arm on. */
static void gus_start(isa8888_bridge *br, uint8_t kick, uint32_t n, const isa8888_dma_state *st) {
  uint32_t rate, expect_ms, timeout, i;
  uint64_t now;
  uint16_t data_port = (uint16_t)(br->cfg.base + GUS_DATAHI);
  int up_lvl = ISA8888_LOG_DEBUG;
  uint8_t hw_kick;
  gus_xfer *x = &br->xf;

  rate = br->cfg.ddma_rate;
  expect_ms = (uint32_t)(((uint64_t)n * 1000u) / rate);
  /* Give the IT8888 a moment after the previous finish before the next arm. */
  now = br->be.now_us(br->be.ctx);
  if (br->t_last_finish) {
    uint64_t gap = now - br->t_last_finish, min = (uint64_t)br->cfg.dma_min_gap_ms * 1000u;
    if (gap < min) {
      br->be.sleep_ms(br->be.ctx, (uint32_t)((min - gap + 999u) / 1000u));
      now = br->be.now_us(br->be.ctx);
    }
  }
  br->gus_uploads++;
  /* Per-upload lines: the first ISA8888_DDMA_COMMIT_UPLOADS are committed to
     disk one by one (after a lock the trace's last line is the step that
     hung; the old locks came at uploads 2 and 17), later ones only go to the
     trace without the ~3.5 ms commit each, which at Doom's 140 uploads/s
     cost two thirds of the run (2026-12-12: 35% speed). */
  up_lvl = br->gus_uploads <= ISA8888_DDMA_COMMIT_UPLOADS ? ISA8888_LOG_DEBUG : ISA8888_LOG_STATS;
  logf_(br, up_lvl,
        "GUS DMA #%u: arming ch%d for %u bytes from guest %05X, kick %02X, %u us since the last finish",
        (unsigned)br->gus_uploads, br->cfg.dma, (unsigned)n,
        (unsigned)(st->page_base + st->cur_addr), kick,
        br->t_last_finish ? (unsigned)(now - br->t_last_finish) : 0u);
  timeout = br->cfg.dma_timeout_ms;
  now = br->be.now_us(br->be.ctx);
  if (ddma_arm(br, br->scratch, n,
               now + ((uint64_t)expect_ms + br->cfg.dma_settle_ms + timeout +
                      1000u) * 1000u) != 0) {
    if (!br->dead) {
      gus_skip(br, kick, "DDMA arm failed");
      gus_ddma_give_up(br, "the DDMA arm failed");
    }
    return;
  }
  logf_(br, up_lvl, "GUS DMA: armed, kicking (card gets %02X)",
        br->cfg.gus_raw_kick ? kick : (unsigned)(kick & ~0x38));
  /* A held kick runs at unmask, and the guest may have selected another GF1
     register since: point the card at 41h for the kick and the polls. */
  if (br->gus_reg != GUS_REG_DMACTRL)
    raw_write(br, (uint16_t)(br->cfg.base + GUS_REGSEL), GUS_REG_DMACTRL);
  /* The proven kick was 01h: fastest DMA rate, no DMA IRQ.  Send the card
     the guest's value with the rate bits (3-4) and IRQ enable (5) cleared:
     the rate only slows the upload (and makes its end harder to predict),
     and the guest's IRQ comes from our latch.  Bit 7 (invert MSB) and the
     data-size bit stay, they change what lands in DRAM. */
  hw_kick = br->cfg.gus_raw_kick ? kick : (uint8_t)(kick & ~0x38);
  /* the PIO uploads' copy of DRAM is old from here on */
  for (i = 0; i < n; ++i)
    dram_invalidate(br, ((uint32_t)br->gus_r42 << 4) + i);
  raw_write(br, data_port, hw_kick); /* the only place bit 0 goes to the card */
  br->card41 = hw_kick;
  memset(x, 0, sizeof(*x));
  x->t_kick = br->be.now_us(br->be.ctx);
  x->kick = kick;
  x->hw_kick = hw_kick;
  x->n = n;
  x->lvl = up_lvl;
  x->page_base = st->page_base;
  x->base_addr = st->base_addr;
  x->base_count = st->base_count;
  x->first_ms = expect_ms > br->cfg.dma_settle_ms ? expect_ms : br->cfg.dma_settle_ms;
  /* The first uploads always run here, each step on disk before the next. */
  if (br->cfg.gus_async && br->host.job_start && br->host.job_done &&
      br->gus_uploads > ISA8888_DDMA_COMMIT_UPLOADS) {
    br->wq_reg = br->gus_reg;
    br->wq_n = 0;
    br->stats.gus_async_uploads++;
    br->guest_io = 0;
    br->xf_run = 1;
    if (br->host.job_start(br->host.ctx, gus_xfer_wait, br) == 0)
      return; /* gus_async_busy does the rest */
    br->xf_run = 0;
    br->stats.gus_async_uploads--;
  }
  gus_xfer_wait(br);
  gus_xfer_end(br);
}

/* From the kick to the finish.  With gus_async this runs as the host's job. */
static void gus_xfer_wait(void *arg) {
  isa8888_bridge *br = (isa8888_bridge *)arg;
  gus_xfer *x = &br->xf;
  uint16_t data_port = (uint16_t)(br->cfg.base + GUS_DATAHI);

  /* Two hazards pull against each other (DDMA_PROVEN_2026-12-01.md):
     - CPU ISA cycles during the transfer: polling from t=0 put the IT8888
       into its retry-overflow / FF state, so keep off the bus while it runs;
     - the channel left unmasked after TC: a 30 ms gap froze the machine.
     So, like gus-ddma-wav-stream: stay off the bus until the transfer would
     end at ddma_rate, which defaults to 120 KB/s, the top of what was
     measured at the fastest GF1 rate (110-120 KB/s, which is why the kick
     is sent with the rate bits cleared), so the first look is at or a
     little before the real end; then read reg 41h every dma_poll_ms (1) and finish the
     moment TC shows.  All on the host clock: the backend's sleep is exact.
     Reg 41h is selected (gus_run_transfer) and no guest access reaches the card until this returns. */
  br->be.sleep_ms(br->be.ctx, x->first_ms);
  for (;;) {
    uint64_t t_rd = br->be.now_us(br->be.ctx);
    uint8_t c = raw_read(br, data_port);
    x->polls++;
    /* A GUS read normally takes about 10 us.  One that takes 20 ms means the
       IT8888 is retrying (it hangs after a few such timed-out accesses):
       stop polling now and finish. */
    if (br->be.now_us(br->be.ctx) - t_rd >= 20000u) {
      x->slow = 1;
      break;
    }
    if (c & 0x40) {
      x->tc = 1;
      x->t_tc = br->be.now_us(br->be.ctx);
      break;
    }
    if (br->be.now_us(br->be.ctx) - x->t_kick >= (uint64_t)br->cfg.dma_timeout_ms * 1000u)
      break;
    br->be.sleep_ms(br->be.ctx, br->cfg.dma_poll_ms);
  }
  ddma_finish(br); /* immediately, no grace: see the chunk-1 freeze note */
  x->t_fin = br->be.now_us(br->be.ctx);
  if (br->be.finish_info)
    br->be.finish_info(br->be.ctx, &x->retries, &x->cfg54, &x->cmdstat);
  if (!x->tc && !br->dead) {
    raw_write(br, data_port, (uint8_t)(x->hw_kick & ~0x01)); /* drop DREQ too */
    br->card41 = (uint8_t)(x->hw_kick & ~0x01);
  }
}

/* After the finish, on the emulator's thread: the guest's side of it. */
static void gus_xfer_end(isa8888_bridge *br) {
  const gus_xfer *x = &br->xf;
  const uint64_t t_kick = x->t_kick, t_tc = x->t_tc, t_fin = x->t_fin;
  const uint32_t n = x->n, retries = x->retries, cfg54 = x->cfg54, cmdstat = x->cmdstat;
  const int tc = x->tc, polls = x->polls, slow = x->slow, up_lvl = x->lvl;
  const uint8_t kick = x->kick;
  isa8888_dma_state st;
  br->t_last_finish = t_fin;
  {
    logf_(br, up_lvl,
          "GUS DMA: %s %u us after kick (%d polls, first at %u ms), finished "
          "%u us later; driver: cfg04=%08X retries=%u cfg54=%08X%s",
          tc ? "TC" : "no TC", (unsigned)((tc ? t_tc : t_fin) - t_kick), polls,
          (unsigned)x->first_ms, (unsigned)(tc ? t_fin - t_tc : 0), (unsigned)cmdstat,
          (unsigned)retries, (unsigned)cfg54,
          br->dead ? " - IT8888 NOT RESPONDING" : "");
    if (retries || (cfg54 & 0x00004040u))
      logf_(br, ISA8888_LOG_WARN,
            "IT8888 was slow to answer after a GUS upload (config retries %u, "
            "retry/discard overflow bits %s)",
            (unsigned)retries, (cfg54 & 0x00004040u) ? "set" : "clear");
  }
  if (br->dead)
    return;
  if (br->gus_reg != GUS_REG_DMACTRL) /* give the guest its selection back */
    raw_write(br, (uint16_t)(br->cfg.base + GUS_REGSEL), br->gus_reg);

  if (!tc) {
    br->stats.ddma_timeouts++;
    logf_(br, ISA8888_LOG_WARN,
          "GUS DMA upload of %u bytes: no terminal count after %u ms%s; GF1 "
          "DMA stopped, guest gets TC",
          (unsigned)n, (unsigned)((t_fin - t_kick) / 1000u),
          slow ? " (a 41h poll took over 20 ms)" : "");
    gv_upload(br, kick, n, 0);
    gus_ddma_give_up(br, slow ? "a TC poll was slow" : "no terminal count");
  } else {
    logf_(br, up_lvl, "GUS DMA upload: %u bytes, ctrl 0x%02x",
          (unsigned)n, kick);
    gv_upload(br, kick, n, 1);
    /* gus_async: leave the 8237 alone if the guest has set up its next
       transfer without masking the channel first */
    if (br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma, &st) == 0 && st.page_base == x->page_base &&
        st.base_addr == x->base_addr && st.base_count == x->base_count)
      dma_advance(br, n);
  }
  /* Our poll consumed the card's TC flag (and its IRQ); hand both to the
     guest from latches. */
  br->gus_tc_latch = 1;
  if (kick & 0x20) {
    br->gus_irq_latch = 1;
    gus_update_irq(br, (uint8_t)(br->gus_irq_level | 0x80));
  }
}

static void gus_write(isa8888_bridge *br, uint16_t port, uint8_t val);

/* gus_async: 0 if no upload runs any more (one that just ended is completed
   here, then the guest's held writes go out in order); 1 if one still does. */
static int gus_async_busy(isa8888_bridge *br, int wait) {
  uint32_t i, n;
  uint64_t t0 = 0;
  if (!br->xf_run)
    return 0;
  if (!br->host.job_done(br->host.ctx, 0)) {
    if (!wait)
      return 1;
    t0 = br->be.now_us(br->be.ctx);
    br->host.job_done(br->host.ctx, 1);
    br->stats.gus_async_joins++;
    br->stats.gus_async_join_us += br->be.now_us(br->be.ctx) - t0;
  }
  br->xf_run = 0;
  gus_xfer_end(br);
  n = br->wq_n;
  br->wq_n = 0;
  br->guest_io = 1;
  for (i = 0; i < n && !br->dead; ++i)
    gus_write(br, br->wq_port[i], br->wq_val[i]); /* never a 41h or 4Ch write: no upload starts here */
  br->guest_io = 0;
  return 0;
}

/* Bytes a voice plays from: `ctrl` as written to its register 00h. */
static int gus_voice_plays(const isa8888_bridge *br, uint8_t ctrl, uint32_t addr, uint32_t n) {
  const uint16_t *r = br->gus_vr[br->gus_voice & 0x1Fu];
  uint32_t a[3], lo, hi;
  int i;
  a[0] = ISA8888_GF1_VOICE_ADDR(r[0x02], r[0x03]);
  a[1] = ISA8888_GF1_VOICE_ADDR(r[0x04], r[0x05]);
  a[2] = ISA8888_GF1_VOICE_ADDR(r[0x0A], r[0x0B]);
  for (i = 0; i < 3; ++i)
    if (ctrl & 0x04) /* 16-bit samples: a word address inside its 256 KB bank */
      a[i] = (a[i] & 0xC0000u) | ((a[i] << 1) & 0x3FFFFu);
  lo = hi = a[0];
  for (i = 1; i < 3; ++i) {
    if (a[i] < lo) lo = a[i];
    if (a[i] > hi) hi = a[i];
  }
  return lo < addr + n && hi + 2u > addr;
}

/* A guest access while an upload waits for its turn: 1 = it needs the upload
   done first. */
static int gus_needs_upload(const isa8888_bridge *br, uint16_t port, int write, uint8_t val) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  if (off == GUS_DRAM) {
    uint32_t a = (((uint32_t)(br->gus_r44 >> 8) << 16) | br->gus_r43) & 0xFFFFFu;
    return a - br->df_addr < br->df_n;
  }
  if (!write || (off != GUS_DATALO && off != GUS_DATAHI))
    return 0;
  if (br->gus_reg == GUS_REG_DMACTRL || br->gus_reg == GUS_REG_DMAADDR || br->gus_reg == GUS_REG_RESET)
    return 1;
  return off == GUS_DATAHI && br->gus_reg == 0x00 && !(val & 0x03) && gus_voice_plays(br, val, br->df_addr, br->df_n);
}

/* No upload waits or runs after this. */
static void gus_uploads_done(isa8888_bridge *br) {
  gus_deferred_start(br, 1);
  gus_async_busy(br, 1);
}

/* A guest write during an upload: 1 = held back.  A DMA control or GF1 reset
   write needs the end of the upload first, and so does a full queue. */
static int gus_async_hold(isa8888_bridge *br, uint16_t port, uint8_t val) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  if (!gus_async_busy(br, 0)) {
    if (br->df_on && gus_needs_upload(br, port, 1, val))
      gus_uploads_done(br);
    return 0;
  }
  if (br->wq_n >= GUS_WQ ||
      ((off == GUS_DATAHI || off == GUS_DATALO) && (br->wq_reg == GUS_REG_DMACTRL || br->wq_reg == GUS_REG_RESET))) {
    gus_async_busy(br, 1);
    return 0;
  }
  if (off == GUS_REGSEL)
    br->wq_reg = val;
  br->wq_port[br->wq_n] = port;
  br->wq_val[br->wq_n++] = val;
  br->stats.gus_async_queued++;
  return 1;
}

static void gus_dma_control(isa8888_bridge *br, uint8_t val) {
  uint16_t data_port = (uint16_t)(br->cfg.base + GUS_DATAHI);
  isa8888_dma_state st;

  br->gus_kick_pending = 0; /* any new 41h write replaces a waiting kick */
  if (!(val & 0x01)) {
    raw_write(br, data_port, val);
    br->card41 = val;
    return;
  }
  if (br->cfg.dma < 0 || !br->dma_ok) {
    warn_once(br, WARN_NO_DMA,
              "GUS DMA requested but DMA is not available in the bridge");
    gus_skip(br, val, "no DMA in the bridge");
    return;
  }
  if (val & 0x02) {
    warn_once(br, WARN_GUS_READBACK,
              "GUS DRAM readback over DMA (ISA->RAM) is not supported yet");
    gus_skip(br, val, "DRAM readback");
    return;
  }
  if (val & 0x04) {
    warn_once(br, WARN_DMA16, "16-bit DMA channels are not supported yet");
    gus_skip(br, val, "16-bit channel");
    return;
  }
  if (br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma, &st) == 0 &&
      st.masked) {
    /* Kick before unmask: keep the kick here and send the card the rest of
       the value.  Arm and kick together when the guest unmasks. */
    logf_(br, ISA8888_LOG_DEBUG,
          "GUS DMA: kick %02X while ch%d is masked, held until unmask",
          val, br->cfg.dma);
    raw_write(br, data_port, (uint8_t)(val & ~0x01));
    br->card41 = (uint8_t)(val & ~0x01);
    br->gus_kick_pending = 1;
    br->gus_kick_val = val;
    return;
  }
  gus_run_transfer(br, val);
}
static void gus_write(isa8888_bridge *br, uint16_t port, uint8_t val) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  if (br->gus_vwrite_t && off >= 0x102 && off <= GUS_DATAHI) {
    /* keep voice register writes apart in real time (gus reg write gap) */
    uint64_t now = br->be.now_us(br->be.ctx), due = br->gus_vwrite_t - 1u + br->cfg.gus_reg_gap_us;
    br->gus_vwrite_t = 0;
    if (now < due) {
      uint32_t w = (uint32_t)(due - now);
      if (br->be.spin_us)
        br->be.spin_us(br->be.ctx, w);
      else
        br->be.sleep_ms(br->be.ctx, (w + 999u) / 1000u);
      br->stats.gap_waits++;
      br->stats.gap_us += w;
    }
  }
  switch (off) {
  case GUS_MIX:
    br->gus_mixctl = val;
    break;
  case GUS_REGSEL:
    br->gus_reg = val;
    break;
  case GUS_IRQDMA:
    /* IRQ / DMA latches.  The proven it8888ctl tests never wrote them: the
       PicoGUS keeps the IRQ/DMA it was configured with.  The card's IRQ
       cannot reach the host on the ISA8888 anyway (SERIRQ only has a
       pull-up; INTA#-D# are not connected), and the bridge polls instead.
       So by default the write stays in the bridge. */
    if (!br->cfg.gus_pass_latches) {
      logf_(br, ISA8888_LOG_DEBUG, "GUS %s latch %02X from the guest, not sent to the card",
            (br->gus_mixctl & 0x40) ? "IRQ" : "DMA", val);
      return;
    }
    logf_(br, ISA8888_LOG_DEBUG, "GUS %s latch %02X",
          (br->gus_mixctl & 0x40) ? "IRQ" : "DMA", val);
    break;  case GUS_DATALO:
  case GUS_DATAHI: {
    uint16_t *r = br->gus_reg == GUS_REG_DMAADDR ? &br->gus_r42
                : br->gus_reg == GUS_REG_DRAMLO  ? &br->gus_r43
                : br->gus_reg == GUS_REG_DRAMHI  ? &br->gus_r44 : NULL;
    if (r)
      *r = off == GUS_DATALO ? (uint16_t)((*r & 0xFF00u) | val)
                             : (uint16_t)((*r & 0x00FFu) | ((uint16_t)val << 8));
    if (br->cfg.gus_irq_trace && (br->gus_reg == 0x45 || br->gus_reg == 0x46 ||
                                  br->gus_reg == 0x47 || br->gus_reg == GUS_REG_RESET))
      logf_(br, ISA8888_LOG_STATS, "GUS reg %02X %s= %02X%s", br->gus_reg,
            off == GUS_DATALO ? "lo " : "", val,
            br->gus_reg == 0x45 ? " (timer control)" : br->gus_reg == 0x46 ? " (timer 1 count)"
            : br->gus_reg == 0x47 ? " (timer 2 count)" : " (reset)");
    if (off == GUS_DATAHI && br->gus_reg == 0x45)
      br->gus_serviced = 1; /* timer IRQ acknowledged */
    if (off == GUS_DATALO)
      break;
  }
    if (br->gus_reg == GUS_REG_DMACTRL) {
      gus_dma_control(br, val);
      return;
    }
    if (br->gus_reg == GUS_REG_RESET)
      br->gus_4c = val;
    if (br->gus_reg == GUS_REG_RESET && !(val & 0x01)) {
      if (br->dram_valid) /* the card's DRAM state is the guest's again */
        memset(br->dram_valid, 0, 0x100000u / 8u);
      br->gus_tc_latch = 0;
      br->gus_irq_latch = 0;
      br->gus_kick_pending = 0;
    }
    break;
  case 0x008:
  case 0x009:
    if (br->cfg.gus_irq_trace)
      logf_(br, ISA8888_LOG_STATS, "GUS %s = %02X", off == 8 ? "2x8 (timer command)" : "2x9 (timer data)", val);
    break;
  case GUS_DRAM: /* the guest pokes DRAM itself: forget what we know there */
    dram_invalidate(br, ((uint32_t)(br->gus_r44 >> 8) << 16) | br->gus_r43);
    gv_poke(br, val);
    break;
  case 0x102:
    br->gus_voice = val;
    break;
  default:
    break;
  }
  raw_write(br, port, val);
  if (off == GUS_DATAHI && br->gus_reg <= 0x0D && br->cfg.gus_reg_gap_us)
    br->gus_vwrite_t = br->be.now_us(br->be.ctx) + 1u; /* 0 = none */
  if (off == GUS_DATALO) {
    br->gus_wlo = val;
    br->gus_lo_pending = 1;
  } else if (off == GUS_DATAHI || off == GUS_REGSEL || off == 0x102) {
    br->gus_lo_pending = 0;
  }
  if (off == GUS_DATAHI && br->gus_reg <= 0x0D) {
    int wide = br->gus_reg == 0x01 || (br->gus_reg >= 0x02 && br->gus_reg <= 0x05) ||
               br->gus_reg == 0x09 || br->gus_reg == 0x0A || br->gus_reg == 0x0B;
    br->gus_vr[br->gus_voice & 0x1Fu][br->gus_reg] =
        wide ? (uint16_t)(((uint16_t)val << 8) | br->gus_wlo) : val;
  }
  /* irq trace: every voice register write.  8-bit registers (00 control,
     06-08 ramp, 0C pan, 0D volume control) are written on the data-high
     port; 16-bit ones (01 freq, 02-05 start/end, 09 volume, 0A-0B position)
     are executed by the high byte, with the low byte written just before. */
  if (br->cfg.gus_irq_trace && off == GUS_DATAHI && br->gus_reg <= 0x0D &&
      br->gus_reg != 0x00 && br->gus_reg != 0x0D) {
    int wide = br->gus_reg == 0x01 || (br->gus_reg >= 0x02 && br->gus_reg <= 0x05) ||
               br->gus_reg == 0x09 || br->gus_reg == 0x0A || br->gus_reg == 0x0B;
    if (wide)
      logf_(br, ISA8888_LOG_STATS, "GUS voice %2u reg %02X = %02X%02X", br->gus_voice & 0x1Fu,
            br->gus_reg, val, br->gus_wlo);
    else
      logf_(br, ISA8888_LOG_STATS, "GUS voice %2u reg %02X = %02X", br->gus_voice & 0x1Fu,
            br->gus_reg, val);
  }
  if (br->cfg.gus_irq_trace && off == GUS_DATAHI &&
      (br->gus_reg == 0x00 || br->gus_reg == 0x0D)) {
    uint64_t now = br->be.now_us(br->be.ctx);
    char rb[24] = "";
    if ((val & 0x03) == 0x03) {
      /* a stop: read the voice's control back (reg 80h/8Dh) to see whether
         the card took it, then reselect the guest's register */
      uint16_t sel = (uint16_t)(br->cfg.base + GUS_REGSEL);
      raw_write(br, sel, (uint8_t)(br->gus_reg | 0x80));
      snprintf(rb, sizeof(rb), ", card reads %02X", raw_read(br, port));
      raw_write(br, sel, br->gus_reg);
    }
    logf_(br, ISA8888_LOG_STATS, "GUS voice %2u reg %02X = %02X (%u us after the last)%s",
          br->gus_voice & 0x1Fu, br->gus_reg, val,
          (unsigned)(now - br->gus_vtrace_t), rb);
    br->gus_vtrace_t = now;
  }
}

static uint8_t gus_read(isa8888_bridge *br, uint16_t port) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  uint8_t v;
  if (br->df_on && off == GUS_DATAHI && br->gus_reg == GUS_REG_DMACTRL)
    v = (uint8_t)(br->df_kick & ~0x40); /* the upload that waits looks like one that runs */
  else
    v = raw_read(br, port);
  if (off == GUS_IRQSTAT) {
    br->gus_serviced = 1;
    if (br->gus_irq_latch)
      v |= 0x80;
  } else if ((off == GUS_DATAHI || off == GUS_DATALO) && br->gus_reg == 0x8F) {
    if (br->cfg.gus_irq_trace)
      logf_(br, ISA8888_LOG_STATS, "GUS reg 8F read: %02X (voice %u%s%s)", v, v & 0x1Fu,
            (v & 0x40) ? "" : ", ramp", (v & 0x80) ? "" : ", wave");
    br->gus_serviced = 1; /* voice IRQ acknowledged */
  } else if (off == GUS_DATAHI && br->gus_reg == GUS_REG_DMACTRL) {
    /* Reading 41h reports TC in bit 6 and clears it and the DMA IRQ. */
    if (br->gus_tc_latch)
      v |= 0x40;
    br->gus_tc_latch = 0;
    if (br->gus_irq_latch) {
      br->gus_irq_latch = 0;
      gus_update_irq(br, (uint8_t)(br->gus_irq_level & 0x7F));
    }
    br->gus_serviced = 1;
  } else if (off == GUS_DRAM) {
    gv_peek(br, v);
  }
  if (br->cfg.gus_irq_trace && br->gus_reg >= 0x80 && br->gus_reg <= 0x8D) {
    /* voice register reads (position 8A/8B: low byte read first) */
    if (off == GUS_DATALO)
      br->gus_rlo = v;
    else if (off == GUS_DATAHI)
      logf_(br, ISA8888_LOG_STATS, "GUS voice %2u reg %02X read: %02X (low byte %02X)",
            br->gus_voice & 0x1Fu, br->gus_reg, v, br->gus_rlo);
  }
  return v;
}

/* GF1 voice address registers (isa8888_gf1.h) */
#define gf1_addr(hi, lo) ISA8888_GF1_VOICE_ADDR(hi, lo)

static uint16_t gus_read16(isa8888_bridge *br, uint8_t reg) {
  uint8_t lo, hi;
  raw_write(br, (uint16_t)(br->cfg.base + GUS_REGSEL), reg);
  lo = raw_read(br, (uint16_t)(br->cfg.base + GUS_DATALO));
  hi = raw_read(br, (uint16_t)(br->cfg.base + GUS_DATAHI));
  return (uint16_t)(((uint16_t)hi << 8) | lo);
}

/*
 * gus voice watch ms: every this many ms of real time, read the position of
 * each voice the guest left running with rollover on and loop off (Duke 3D's
 * streaming voices) and log it next to the start and end the guest set.  A
 * voice far past its end is playing on through card memory (the "every
 * instrument" run-through).  Reads only: the guest's voice and register
 * selection are put back, and nothing is sampled while the guest is half
 * way through a 16-bit register write.
 */
static void gus_voice_watch(isa8888_bridge *br) {
  uint64_t now;
  unsigned v;
  if (!br->cfg.gus_watch_ms || br->gus_lo_pending || br->dead)
    return;
  now = br->be.now_us(br->be.ctx);
  if (br->gus_watch_t && now - br->gus_watch_t < (uint64_t)br->cfg.gus_watch_ms * 1000u)
    return;
  br->gus_watch_t = now;
  for (v = 0; v < 32; v++) {
    const uint16_t *r = br->gus_vr[v];
    uint32_t pos, start, end, past;
    uint8_t ctrl;
    if ((r[0x00] & 0x0B) != 0 || !(r[0x0D] & 0x04) || (r[0x00] & 0x40))
      continue; /* not running, looping, rollover off, or backwards */
    raw_write(br, (uint16_t)(br->cfg.base + 0x102), (uint8_t)v);
    raw_write(br, (uint16_t)(br->cfg.base + GUS_REGSEL), 0x80);
    ctrl = raw_read(br, (uint16_t)(br->cfg.base + GUS_DATAHI));
    {
      uint16_t hi = gus_read16(br, 0x8A), lo = gus_read16(br, 0x8B);
      pos = gf1_addr(hi, lo);
    }
    start = gf1_addr(r[0x02], r[0x03]);
    end = gf1_addr(r[0x04], r[0x05]);
    past = (pos - end) & 0xFFFFFu; /* forward distance past the end */
    br->stats.watch_samples++;
    if (past < 0x80000u && past > 1024u && !(ctrl & 0x03)) {
      br->stats.watch_escapes++;
      if (br->gus_watch_logged < 400u) {
        br->gus_watch_logged++;
        logf_(br, ISA8888_LOG_STATS,
              "GUS voice watch: voice %u at %05X, %u bytes past its end %05X (start %05X, card ctrl %02X): "
              "running on through card memory",
              v, pos, past, end, start, ctrl);
      }
    } else if (br->cfg.gus_irq_trace) {
      logf_(br, ISA8888_LOG_STATS, "GUS voice watch: voice %u at %05X, start %05X, end %05X, card ctrl %02X",
            v, pos, start, end, ctrl);
    }
  }
  raw_write(br, (uint16_t)(br->cfg.base + 0x102), br->gus_voice);
  raw_write(br, (uint16_t)(br->cfg.base + GUS_REGSEL), br->gus_reg);
}

static void gus_poll_status(isa8888_bridge *br) {
  uint8_t s;
  /* 2x6 only: reading it changes nothing on the GF1 (8Fh, which acknowledges
     a wave IRQ, is only ever read by the guest), and it leaves the guest's
     voice and register selection alone. */
  s = raw_read(br, (uint16_t)(br->cfg.base + GUS_IRQSTAT));
  if (br->dead)
    return;
  if (br->gus_irq_latch)
    s |= 0x80;
  gus_update_irq(br, s);
  gus_voice_watch(br);
}

static void gus_tick(isa8888_bridge *br) {
  if (br->cfg.irq < 0)
    return;
  if (br->gus_poll_phase++ % br->cfg.status_poll_ticks != 0)
    return;
  if (br->irq_line && !br->gus_irq_level) {
    gus_voice_watch(br);
    return;
  }
  gus_poll_status(br); /* status poll, then the voice watch if it is on */
}

/* ----------------------------------------------------------------- NE2000 */

/* DP8390 page 0: CR 00h, ISR 07h (read/ack), IMR 0Fh (write).  Data port
   base+10h-17h, reset port base+18h-1Fh.  The rev 00 ISA8888 board has no
   IRQ line, so the guest's IRQ follows (ISR & IMR & 7Fh), read by the bridge
   while the guest has page 0 selected (proven register map on the
   EN-2000PXA, dev_ne2k_prom.ps1 2026-12-14). */
#define NE_CR 0x00
#define NE_ISR 0x07
#define NE_IMR 0x0F
#define NE_DATA 0x10
#define NE_RESET 0x18

static void ne_update_irq(isa8888_bridge *br, uint8_t isr) {
  int pend = (isr & br->ne_imr & 0x7Fu) != 0;
  if (br->cfg.irq < 0)
    return;
  if (pend && !br->ne_irq_level) {
    br->ne_irq_level = 1;
    irq_raise(br);
  } else if (!pend && br->ne_irq_level) {
    br->ne_irq_level = 0;
    irq_lower(br);
  }
}

/* The bridge's own ISR read: page 0 only (on page 1, offset 07h is CURR). */
static void ne_poll(isa8888_bridge *br) {
  uint8_t isr;
  if (br->dead || br->cfg.irq < 0)
    return;
  if (br->ne_page != 0) {
    br->stats.ne_poll_skips++;
    return;
  }
  isr = raw_read(br, (uint16_t)(br->cfg.base + NE_ISR));
  br->stats.ne_isr_polls++;
  if (!br->dead)
    ne_update_irq(br, isr);
}

/* An RTL8019 looks at IOCS16# when it is reset: in an 8-bit slot it only
   takes byte transfers (DCR WTS = 0), has 8 KB of its buffer RAM at 4000h
   (PSTOP at most 60h) and gives 42h 42h at the end of its PROM instead of
   57h 57h.  DOS drivers expect the 16-bit card: WTS = 1, a ring up to 7Fh.
   In ne8 mode the bridge keeps the guest's view and changes only these:
   - DCR goes to the card with WTS = 0; one guest access at the data port
     moves two bytes when the guest has WTS = 1, as on the 16-bit card.
   - PSTOP over 60h goes to the card as 60h, and BNRY = the guest's last page
     as 5Fh, both back on reads.  The card itself makes the page numbers in
     the packet headers and wraps its remote DMA at PSTOP, so the guest never
     sees a page past 5Fh.
   - The PROM signature reads 57h.
   - A data port access past the remote byte count (the last word of an odd
     length) does not go to the card: it has nothing left to move, and an 8390
     may hold the bus until it does. */
#define NE_PSTOP 0x02
#define NE_BNRY 0x03
#define NE_DCR 0x0E
#define NE_WTS 0x01
#define NE8_STOP 0x60

static uint8_t ne8_data_read(isa8888_bridge *br) {
  uint8_t v;
  if (!br->ne_left)
    return 0xFF;
  br->ne_left--;
  v = raw_read(br, (uint16_t)(br->cfg.base + NE_DATA));
  if (br->ne_raddr >= 0x1Cu && br->ne_raddr <= 0x1Fu && v == 0x42)
    v = 0x57;
  br->ne_raddr++;
  return v;
}
static uint16_t ne8_data_read16(isa8888_bridge *br) {
  uint16_t v;
  if (!br->ne8_word || br->ne_raddr < 0x20u || br->ne_left < 2) {
    v = ne8_data_read(br);
    return (uint16_t)(v | ((uint16_t)ne8_data_read(br) << 8));
  }
  v = raw_read16(br, (uint16_t)(br->cfg.base + NE_DATA));
  br->ne_raddr = (uint16_t)(br->ne_raddr + 2u);
  br->ne_left = (uint16_t)(br->ne_left - 2u);
  return v;
}
static void ne8_data_write(isa8888_bridge *br, uint8_t v) {
  if (!br->ne_left)
    return;
  if (br->ne_raddr >= 0x6000u)
    warn_once(br, 0x20000000u, "NE2000 in an 8-bit slot: the program writes to buffer RAM past 5FFFh, "
                               "which the card does not have there");
  br->ne_left--;
  br->ne_raddr++;
  raw_write(br, (uint16_t)(br->cfg.base + NE_DATA), v);
}
static void ne8_data_write16(isa8888_bridge *br, uint16_t v) {
  if (!br->ne8_word || br->ne_left < 2 || br->ne_raddr >= 0x6000u) {
    ne8_data_write(br, (uint8_t)v);
    ne8_data_write(br, (uint8_t)(v >> 8));
    return;
  }
  raw_write16(br, (uint16_t)(br->cfg.base + NE_DATA), v);
  br->ne_raddr = (uint16_t)(br->ne_raddr + 2u);
  br->ne_left = (uint16_t)(br->ne_left - 2u);
}

/* What the card gets for a guest register write in ne8 mode. */
static uint8_t ne8_to_card(isa8888_bridge *br, uint16_t off, uint8_t val) {
  if (br->ne_page != 0)
    return val;
  if (off == NE_DCR) {
    br->ne_dcr = val;
    return (uint8_t)(val & ~NE_WTS);
  }
  if (off == NE_PSTOP) {
    br->ne_pstop = val;
    return val > NE8_STOP ? NE8_STOP : val;
  }
  if (off == NE_BNRY && br->ne_pstop > NE8_STOP && val >= NE8_STOP)
    return NE8_STOP - 1;
  if (off == 0x08 || off == 0x09)
    br->ne_rsar[off - 0x08] = val;
  if (off == 0x0A || off == 0x0B)
    br->ne_rbcr[off - 0x0A] = val;
  return val;
}
static uint8_t ne8_from_card(const isa8888_bridge *br, uint16_t off, uint8_t v) {
  if (br->ne_page == 0 && off == NE_BNRY && br->ne_pstop > NE8_STOP && v == NE8_STOP - 1)
    return (uint8_t)(br->ne_pstop - 1u);
  if (br->ne_page == 2 && off == NE_DCR)
    return (uint8_t)((v & ~NE_WTS) | (br->ne_dcr & NE_WTS));
  if (br->ne_page == 2 && off == NE_PSTOP && br->ne_pstop > NE8_STOP && v == NE8_STOP)
    return br->ne_pstop;
  return v;
}

static void ne_remote_start(isa8888_bridge *br, uint16_t addr, uint16_t n, uint8_t cmd) {
  uint16_t b = br->cfg.base;
  raw_write(br, b, 0x22);
  raw_write(br, (uint16_t)(b + 0x07), 0x40);
  raw_write(br, (uint16_t)(b + 0x0A), (uint8_t)n);
  raw_write(br, (uint16_t)(b + 0x0B), (uint8_t)(n >> 8));
  raw_write(br, (uint16_t)(b + 0x08), (uint8_t)addr);
  raw_write(br, (uint16_t)(b + 0x09), (uint8_t)(addr >> 8));
  raw_write(br, b, cmd);
}

/* Before the guest runs: is the card in an 8-bit slot?  Only an RTL8019 says
   so (ID 50h 70h at 0Ah/0Bh on page 0); any other chip is taken for 16-bit
   unless `ne_bus` is 8.  Then a pattern goes to the buffer RAM and back, to
   see whether the IT8888 splits a 16-bit cycle here into two byte cycles
   (ports +10h and +11h, both the data port): one driver call for two bytes.
   Leaves the NIC stopped, as after a reset. */
static void ne_detect(isa8888_bridge *br) {
  uint16_t b = br->cfg.base, dp = (uint16_t)(b + NE_DATA);
  uint8_t id0, id1, prom[32], back[16];
  unsigned i;
  if (br->cfg.ne_bus == 16)
    return;
  raw_write(br, b, 0x21);
  id0 = raw_read(br, (uint16_t)(b + 0x0A));
  id1 = raw_read(br, (uint16_t)(b + 0x0B));
  if (br->dead)
    return;
  if (br->cfg.ne_bus != 8 && !(id0 == 0x50 && id1 == 0x70)) {
    logf_(br, ISA8888_LOG_INFO, "NE2000: chip ID %02X %02X, not an RTL8019: taken for a card in a 16-bit slot (ne2k bus)", id0, id1);
    return;
  }
  raw_write(br, (uint16_t)(b + NE_IMR), 0x00);
  raw_write(br, (uint16_t)(b + NE_DCR), 0x48);
  raw_write(br, (uint16_t)(b + 0x0C), 0x20); /* RCR: monitor */
  raw_write(br, (uint16_t)(b + 0x0D), 0x02); /* TCR: internal loopback */
  ne_remote_start(br, 0x0000, sizeof(prom), 0x0A);
  for (i = 0; i < sizeof(prom); ++i)
    prom[i] = raw_read(br, dp);
  if (br->dead)
    return;
  if (br->cfg.ne_bus == 8 || (prom[28] == 0x42 && prom[30] == 0x42)) {
    br->ne8 = 1;
    if (br->be.port_read16 && br->be.port_write16) {
      int ok = 1;
      ne_remote_start(br, 0x4000, sizeof(back), 0x12);
      for (i = 0; i < sizeof(back); i += 2)
        raw_write16(br, dp, (uint16_t)((0xA0u + i) | ((0x51u + i) << 8)));
      (void)raw_read(br, (uint16_t)(b + NE_ISR));
      ne_remote_start(br, 0x4000, sizeof(back), 0x0A);
      for (i = 0; i < sizeof(back); ++i)
        back[i] = raw_read(br, dp);
      for (i = 0; i < sizeof(back); i += 2)
        ok = ok && back[i] == (uint8_t)(0xA0u + i) && back[i + 1] == (uint8_t)(0x51u + i);
      ne_remote_start(br, 0x4000, sizeof(back), 0x0A);
      for (i = 0; i < sizeof(back); i += 2)
        ok = raw_read16(br, dp) == (uint16_t)((0xA0u + i) | ((0x51u + i) << 8)) && ok;
      br->ne8_word = (uint8_t)(ok && !br->dead);
    }
    logf_(br, ISA8888_LOG_INFO, "NE2000: the card is in an 8-bit slot: byte mode, 8 KB buffer, shown to DOS as the 16-bit card; %s",
          br->ne8_word ? "two bytes per driver call" : "one byte per driver call");
  } else {
    logf_(br, ISA8888_LOG_INFO, "NE2000: RTL8019 in a 16-bit slot");
  }
  raw_write(br, b, 0x21);
  raw_write(br, (uint16_t)(b + 0x0A), 0x00);
  raw_write(br, (uint16_t)(b + 0x0B), 0x00);
  raw_write(br, (uint16_t)(b + NE_ISR), 0xFF);
  (void)raw_read(br, (uint16_t)(b + NE_ISR));
}

static void ne_write(isa8888_bridge *br, uint16_t port, uint8_t val) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  if (br->ne8) {
    if (off >= NE_DATA && off < NE_RESET) {
      if (br->ne_dcr & NE_WTS)
        ne8_data_write16(br, val);
      else
        ne8_data_write(br, val);
      return;
    }
    if (off < NE_DATA)
      raw_write(br, port, ne8_to_card(br, off, val));
    else
      raw_write(br, port, val);
    if (off == NE_CR && ((val & 0x38) == 0x08 || (val & 0x38) == 0x10)) {
      br->ne_raddr = (uint16_t)(br->ne_rsar[0] | ((uint16_t)br->ne_rsar[1] << 8));
      br->ne_left = (uint16_t)(br->ne_rbcr[0] | ((uint16_t)br->ne_rbcr[1] << 8));
    } else if ((off == NE_CR && (val & 0x20)) || off >= NE_RESET) {
      br->ne_left = 0; /* remote DMA ended or aborted */
    }
  } else {
    raw_write(br, port, val);
  }
  if (off >= NE_RESET && off <= 0x1F) {
    /* reset: the 8390 comes back stopped on page 0 with interrupts masked */
    br->stats.ne_resets++;
    br->ne_page = 0;
    br->ne_imr = 0;
    ne_update_irq(br, 0);
    return;
  }
  if (off == NE_CR) {
    br->ne_page = (uint8_t)(val >> 6);
    return;
  }
  if (br->ne_page == 0 && off == NE_IMR) {
    br->ne_imr = val;
    ne_poll(br); /* the line follows the new mask at once, as on the card */
  } else if (br->ne_page == 0 && off == NE_ISR) {
    ne_poll(br); /* an acknowledge: lower the line if nothing is left */
  }
}

static uint8_t ne_read(isa8888_bridge *br, uint16_t port) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  uint8_t v;
  if (br->ne8 && off >= NE_DATA && off < NE_RESET)
    return br->ne_dcr & NE_WTS ? (uint8_t)ne8_data_read16(br) : ne8_data_read(br);
  v = raw_read(br, port);
  if (br->dead)
    return v;
  if (br->ne8 && off < NE_DATA)
    v = ne8_from_card(br, off, v);
  if (off >= NE_RESET && off <= 0x1F) {
    br->stats.ne_resets++;
    br->ne_page = 0;
    br->ne_imr = 0;
    ne_update_irq(br, 0);
  } else if (off == NE_CR) {
    br->ne_page = (uint8_t)(v >> 6);
  } else if (off == NE_ISR && br->ne_page == 0) {
    ne_update_irq(br, v); /* the guest's own read is a free poll */
  }
  return v;
}

static void ne_tick(isa8888_bridge *br) {
  if (br->cfg.irq < 0)
    return;
  if (br->ne_poll_phase++ % (br->cfg.status_poll_ticks ? br->cfg.status_poll_ticks : 1u) != 0)
    return;
  if ((br->irq_line && !br->ne_irq_level) || (br->be.busy && br->be.busy(br->be.ctx)))
    return;
  ne_poll(br);
}

static int ne_is_data(const isa8888_bridge *br, uint16_t port) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  return br->cfg.card == ISA8888_CARD_NE2K && off >= NE_DATA && off < NE_RESET;
}

/* --------------------------------------------------------------------- SB */

#define SB_RESET 0x6
#define SB_WRITE 0xC
#define SB_RSTAT 0xE
#define SB_RDATA 0xA
#define SB_RSTAT16 0xF

/* The current transfer's block-end bit in mixer 82h and its acknowledge
   port: 8-bit bit 0 / 2xEh, SB16 16-bit (ses.w16) bit 1 / 2xFh. */
static uint8_t ses_ibit(const isa8888_bridge *br) {
  return br->ses.w16 ? 2u : 1u;
}
static uint16_t ses_ackport(const isa8888_bridge *br) {
  return (uint16_t)(br->cfg.base + (br->ses.w16 ? SB_RSTAT16 : SB_RSTAT));
}

/* DSP commands that answer with bytes the game reads after polling 2xEh. */
static int dsp_replies(uint8_t c) {
  /* 2026-12-14: F9h (8051 RAM read), E2h (DSP identify) and D8h (speaker
     status) added: each answers one byte in the PicoGUS v4.1.1 firmware */
  return c == 0xE0 || c == 0xE1 || c == 0xE3 || c == 0xE8 || c == 0xF8 || c == 0x04 || c == 0x20 ||
         c == 0x2C || c == 0x24 || c == 0xF9 || c == 0xE2 || c == 0xD8;
}


static uint8_t dsp_arg_count(uint8_t cmd) {
  if (cmd >= 0xB0 && cmd <= 0xCF)
    return 3;
  switch (cmd) {
  case 0x10: case 0x38: case 0x40: case 0xE0: case 0xE2: case 0xE4:
  case 0x0F: case 0xF9:
    return 1;
  case 0x14: case 0x16: case 0x17: case 0x24: case 0x41: case 0x42:
  case 0x48: case 0x74: case 0x75: case 0x76: case 0x77: case 0x80:
  case 0x05: case 0x0E:
  case 0xFA: /* 2026-12-14: 8051 RAM write, address then value (PicoGUS
                v4.1.1 sbdsp.cpp DSP_8051_WRITE; DMX sent it on SB Pro):
                without this its two bytes were parsed as commands */
    return 2;
  default:
    return 0;
  }
}

static uint32_t usec_for(uint32_t bytes, uint32_t rate) {
  return (uint32_t)(((uint64_t)bytes * 1000000u) / rate);
}

/* Rule 5 timings.  The card holds at most one request after D0h or a DSP
   reset; a live channel serves it within microseconds (one DDMA cycle). */
#define SB_DRQ_SETTLE_US 2000u
/* DAh: finish this long after the estimated end of the last block, so the
   card is past its last byte even if its clock runs a little slow. */
#define SB_STOP_GUARD_US 50000u
#define SB_HOLD_RING 4096u

static void sb_wait_until(isa8888_bridge *br, uint64_t t) {
  uint64_t now = br->be.now_us(br->be.ctx);
  if (now >= t)
    return;
  if (br->be.spin_us)
    br->be.spin_us(br->be.ctx, (uint32_t)(t - now));
  else if (br->be.sleep_ms)
    br->be.sleep_ms(br->be.ctx, (uint32_t)((t - now + 999u) / 1000u));
}

/* Rule 5 stop by the bridge itself (emulator exit, slow-access stop): a DSP
   reset while the channel is live, then SB_DRQ_SETTLE_US for the live
   channel to serve the card's last request.  The caller finishes. */
static void sb_card_stop(isa8888_bridge *br, const char *why) {
  uint16_t rp = (uint16_t)(br->cfg.base + SB_RESET);
  if (br->in_card_stop || br->dead || !br->armed)
    return;
  br->in_card_stop = 1;
  logf_(br, ISA8888_LOG_INFO,
        "SB %s: DSP reset while the DMA channel is still live, then %u us for "
        "the card's last request, then finish", why, SB_DRQ_SETTLE_US);
  raw_write(br, rp, 0x01);
  sb_wait_until(br, br->be.now_us(br->be.ctx) + 10u);
  raw_write(br, rp, 0x00);
  sb_wait_until(br, br->be.now_us(br->be.ctx) + SB_DRQ_SETTLE_US);
  br->stats.sb_card_stops++;
  br->in_card_stop = 0;
}

static void sb_arm_segment(isa8888_bridge *br);
static void ses_pause(isa8888_bridge *br);
static void sb_write(isa8888_bridge *br, uint16_t port, uint8_t val);

/* Rule 5: the guest masked its channel (or has not unmasked it yet) while
   the card may ask for bytes.  A real 8237 would just leave DREQ waiting;
   here the real channel stays live and the card hears silence until the
   guest unmasks, stops or resets the card.  A ring stays armed (its data
   becomes silence); otherwise a silence buffer is armed (finish + arm, the
   short gap of a segment boundary): an auto-init ring with sb ring, else a
   segment that sb_service re-arms before it runs out. */
static void sb_hold(isa8888_bridge *br) {
  sb_run *r = &br->run;
  uint32_t n;
  int ring;
  if (r->hold || br->dead || !br->dma_ok)
    return;
  if (r->ring && br->armed) {
    n = r->ring_len;
    memset(br->scratch, 0x80, n);
    if (br->be.dma_write(br->be.ctx, 0, br->scratch, n) == 0)
      memcpy(br->shadow, br->scratch, n);
    ring = 1;
  } else {
    ring = br->cfg.sb_ring && br->be.ddma_arm_ring != NULL;
    n = ring ? SB_HOLD_RING : br->buf_size;
    if (n > br->buf_size)
      n = br->buf_size;
    memset(br->scratch, 0x80, n);
    if (ring) {
      if (br->armed)
        ddma_finish(br);
      if (br->dead)
        return;
      if (br->be.dma_write(br->be.ctx, 0, br->scratch, n) != 0 ||
          r6_guard(br, "ddma ring arm (hold)") != 0 ||
          br->be.ddma_arm_ring(br->be.ctx, (unsigned)br->cfg.dma, n) != 0) {
        logf_(br, ISA8888_LOG_ERROR, "SB: could not keep the DMA channel live on "
              "silence; the card's DREQ may stay pending (reboot before the next run)");
        return;
      }
      memcpy(br->shadow, br->scratch, n);
      br->armed = 1;
      br->stats.ddma_arms++;
    } else if (ddma_arm(br, br->scratch, n, 0) != 0) {
      logf_(br, ISA8888_LOG_ERROR, "SB: could not keep the DMA channel live on "
            "silence; the card's DREQ may stay pending (reboot before the next run)");
      return;
    }
    r->ring = 0;
  }
  r->hold = 1;
  r->hold_ring = ring;
  r->hold_len = n;
  r->hold_t0 = br->be.now_us(br->be.ctx);
  br->stats.sb_holds++;
}

static void sb_arm_segment(isa8888_bridge *br) {
  sb_run *r = &br->run;
  isa8888_dma_state st;
  uint32_t total, slack;
  uint64_t now, deadline;

  r->wait_unmask = 0;
  if (br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma, &st) != 0 ||
      st.masked || !dma_state_ok(br, &st)) {
    /* Nothing to play from (yet): the card still asks once its command
       lands, so keep the channel live on silence (rule 5) until the guest
       unmasks a usable channel, stops or resets the card. */
    r->wait_unmask = 1;
    sb_hold(br);
    return;
  }
  r->hold = 0;
  r->hold_ring = 0;
  map_from_state(&r->map, &st);

  if (r->into_block >= r->block)
    r->into_block %= r->block;
  r->ring = 0;
  /* Ring: only from the top of the guest's auto-init buffer, so the IT8888's
     reload address is the guest's base address (a real 8237 reloads there). */
  if (r->autoinit && br->cfg.sb_ring && br->be.ddma_arm_ring && st.autoinit &&
      st.cur_addr == st.base_addr && st.cur_count == st.base_count &&
      r->map.base_len <= br->buf_size && r->map.base_len >= 64u) {
    r->ring_len = r->map.base_len;
    stream_read(br, &r->map, 0, br->scratch, r->ring_len);
    if (br->dead || !br->dma_ok)
      goto fail;
    if (br->armed)
      ddma_finish(br);
    if (br->dead)
      goto fail;
    if (br->be.dma_write(br->be.ctx, 0, br->scratch, r->ring_len) != 0) {
      logf_(br, ISA8888_LOG_ERROR, "host DMA buffer write of %u bytes failed",
            (unsigned)r->ring_len);
      goto fail;
    }
    memcpy(br->shadow, br->scratch, r->ring_len);
    if (r6_guard(br, "ddma ring arm") != 0)
      goto fail;
    if (br->be.ddma_arm_ring(br->be.ctx, (unsigned)br->cfg.dma, r->ring_len) != 0) {
      logf_(br, ISA8888_LOG_ERROR, "ddma auto-init ring arm failed (ch %d, %u bytes)",
            br->cfg.dma, (unsigned)r->ring_len);
      goto fail;
    }
    br->armed = 1;
    br->stats.ddma_arms++;
    br->stats.sb_ring_arms++;
    r->ring = 1;
    r->seg_len = r->armed_len = r->ring_len;
    r->reported = 0;
    r->t0 = br->be.now_us(br->be.ctx);
    br->sb_just_started = 1;
    return;
  fail:
    r->active = 0;
    return;
  }
  if (r->autoinit) {
    /* Whole blocks up to sb_run_max, so the segment ends on an IRQ. */
    uint32_t k = br->cfg.sb_run_max / r->block;
    total = (k ? k : 1) * r->block;
    slack = br->cfg.sb_slack;
  } else {
    total = r->block;
    slack = 0; /* exact count: the real TC coincides with the card stopping */
  }
  r->seg_len = total - r->into_block;
  if (r->seg_len > br->buf_size)
    r->seg_len = br->buf_size;
  r->armed_len = r->seg_len + slack;
  if (r->armed_len > br->buf_size)
    r->armed_len = br->buf_size;
  r->reported = 0;

  stream_read(br, &r->map, 0, br->scratch, r->armed_len);
  now = br->be.now_us(br->be.ctx);
  if (r->autoinit)
    deadline = now + usec_for(r->seg_len + (r->armed_len - r->seg_len) * 3 / 4,
                              r->rate);
  else
    deadline = now + usec_for(r->seg_len, r->rate) + 250000u;
  if (ddma_arm(br, br->scratch, r->armed_len, deadline) != 0) {
    r->active = 0;
    return;
  }
  r->t0 = br->be.now_us(br->be.ctx);
  br->sb_just_started = 1;
}

static void sb_stop(isa8888_bridge *br) {
  if (!br->ses.on) /* session ring: stays armed (silence costs nothing) */
    ddma_finish(br);
  br->run.active = 0;
}

/* Bytes the card has consumed from the current segment by now. */
static uint32_t sb_estimate(isa8888_bridge *br, uint64_t now, uint64_t *el) {
  sb_run *r = &br->run;
  uint64_t elapsed = now > r->t0 ? now - r->t0 : 0;
  uint64_t est = (elapsed * r->rate) / 1000000u;
  uint32_t cap = r->silence ? r->block : r->armed_len;
  if (el)
    *el = elapsed;
  if (r->ring) /* never ends by itself; 2^32 bytes is days of audio */
    return est > 0xFFFFFFF0u ? 0xFFFFFFF0u : (uint32_t)est;
  return est > cap ? cap : (uint32_t)est;
}

/* Apply progress up to `est` to the emulated 8237 and the block counter.
   Returns the number of block boundaries crossed. */
static unsigned sb_account(isa8888_bridge *br, uint32_t est) {
  sb_run *r = &br->run;
  unsigned crossed = 0;
  uint32_t delta;
  if (est <= r->reported)
    return 0;
  delta = est - r->reported;
  r->reported = est;
  dma_advance(br, delta);
  r->into_block += delta;
  while (r->into_block >= r->block) {
    r->into_block -= r->block;
    crossed++;
  }
  return crossed;
}

/* Re-copy the part of the stream the card is about to play: games refill
   their buffer after every IRQ and the IT8888 reads the host copy. */
static void sb_refresh(isa8888_bridge *br, uint32_t est) {
  sb_run *r = &br->run;
  uint32_t n, first, last;
  if (est >= r->armed_len)
    return;
  n = r->armed_len - est;
  if (n > 16384u)
    n = 16384u;
  stream_read(br, &r->map, est, br->scratch, n);
  if (memcmp(br->scratch, br->shadow + est, n) == 0)
    return;
  first = 0;
  while (br->scratch[first] == br->shadow[est + first])
    first++;
  last = n - 1;
  while (br->scratch[last] == br->shadow[est + last])
    last--;
  if (br->be.dma_write(br->be.ctx, est + first, br->scratch + first,
                       last - first + 1) == 0)
    memcpy(br->shadow + est + first, br->scratch + first, last - first + 1);
}

/* Ring: the IT8888 reads the host buffer as a real 8237 would read guest
   memory, live.  Mirror every guest change into it (one span per call). */
static void sb_ring_refresh(isa8888_bridge *br) {
  sb_run *r = &br->run;
  uint32_t first, last, n = r->ring_len;
  stream_read(br, &r->map, 0, br->scratch, n);
  if (memcmp(br->scratch, br->shadow, n) == 0)
    return;
  first = 0;
  while (br->scratch[first] == br->shadow[first])
    first++;
  last = n - 1;
  while (br->scratch[last] == br->shadow[last])
    last--;
  if (br->be.dma_write(br->be.ctx, first, br->scratch + first,
                       last - first + 1) == 0) {
    memcpy(br->shadow + first, br->scratch + first, last - first + 1);
    br->stats.sb_ring_writes++;
  }
}

static void sb_service(isa8888_bridge *br) {
  sb_run *r = &br->run;
  uint64_t now, elapsed;
  uint32_t est;

  if (!r->active)
    return;
  now = br->be.now_us(br->be.ctx);
  if (r->stopping) {
    /* DAh: the card is past its last byte; finish (rule 5). */
    if (now >= r->stop_at) {
      ddma_finish(br);
      r->active = 0;
      r->stopping = 0;
    }
    return;
  }
  if (r->hold) {
    /* Silence segment: re-arm before the card reaches its end. */
    if (!r->hold_ring && br->armed &&
        now - r->hold_t0 >= (uint64_t)usec_for(r->hold_len / 4u * 3u, r->rate ? r->rate : 11025u)) {
      memset(br->scratch, 0x80, r->hold_len);
      if (ddma_arm(br, br->scratch, r->hold_len, 0) == 0)
        r->hold_t0 = br->be.now_us(br->be.ctx);
    }
    return;
  }
  if (r->paused || r->wait_unmask)
    return;
  est = sb_estimate(br, now, &elapsed);

  if (r->silence) {
    if (est >= r->block) {
      r->active = 0;
      irq_raise(br);
    }
    return;
  }

  if (!r->autoinit) {
    /* Single cycle.  The count is exact, so the card stops by itself; wait
       a little past the predicted end so we never cut it short, then finish
       (rule 2) and deliver the IRQ. */
    if (elapsed >= (uint64_t)usec_for(r->seg_len, r->rate) +
                       br->cfg.sb_single_guard_us) {
      ddma_finish(br);
      sb_account(br, r->seg_len);
      r->active = 0;
      if (!br->dead)
        irq_raise(br);
      return;
    }
    if (est > r->seg_len)
      est = r->seg_len;
    if (est == r->seg_len && est > 0)
      est--; /* hold the last byte (and TC) back until the finish above */
    sb_account(br, est);
    sb_refresh(br, est);
    return;
  }

  if (r->ring) {
    unsigned crossed = sb_account(br, est);
    if (crossed && r->exit_auto) {
      /* Rule 5: the card's last block ends within one block of here (its
         block phase can differ from ours after a silence hold); finish
         after that.  The ring keeps feeding it meanwhile. */
      r->stopping = 1;
      r->stop_at = now + usec_for(r->block, r->rate) + SB_STOP_GUARD_US;
      irq_raise(br);
      return;
    }
    sb_ring_refresh(br);
    if (crossed)
      irq_raise(br);
    return;
  }

  /* Auto-init. */
  {
    unsigned crossed = sb_account(br, est);
    if (crossed && r->exit_auto) {
      /* Rule 5: as for the ring, finish one block + guard from here.  The
         segment must still hold a block or more for the card's last bytes:
         if not, re-arm from the 8237 shadow first (segment boundary). */
      if (r->armed_len < est + r->block + 1024u) {
        ddma_finish(br);
        if (br->dead) {
          r->active = 0;
          return;
        }
        sb_arm_segment(br);
        if (!r->active)
          return;
      }
      r->stopping = 1;
      r->stop_at = br->be.now_us(br->be.ctx) + usec_for(r->block, r->rate) + SB_STOP_GUARD_US;
      irq_raise(br);
      return;
    }
    if (est >= r->seg_len) {
      /* End of this segment: the card is already eating into the slack.
         Mask, then re-arm from exactly where the 8237 shadow now stands. */
      ddma_finish(br);
      if (br->dead) {
        r->active = 0;
        return;
      }
      sb_arm_segment(br);
    } else {
      sb_refresh(br, est);
    }
    if (crossed)
      irq_raise(br);
  }
}

/* ---------------------------------------------- SB session ring (option a)

   2026-12-13, after boot 21:11 (sb-step-test 7 reordered: gate right after
   A6h, ARM, settle, 839B auto-init, START, then 48 FF 07 1C with the channel
   live: 10 s and 30 s clean, 162 card IRQs, no missing period).  A config
   cycle after 48h FF 07 failed 3 of 7; after the time constant it never has.

   The channel is armed ONCE, right after the guest's first 40h xx has reached
   the card, as an 8237 auto-init ring over a fixed host buffer (len bytes,
   silence at first), and stays armed until the emulator lets go of the card.
   Between that arm and the exit finish there is no DDMA call at all (no
   config cycle, no DDMA window access): only card port I/O and writes to the
   host buffer (host memory).  ddma_arm/ddma_finish refuse and count
   (stats.sb_ring_ddma_late) anything else.

   (i) Position: no 8237 count reads.  C = bytes the card has taken since the
       arm = c_base + (now - t_anchor) * rate while the card is playing.  The
       card's block IRQ (mixer 82h bit 0, read near each expected block end)
       re-anchors C to the exact block boundary, so the card clock (-932 ppm
       against the host on 21:16) never accumulates; with no card IRQ in time
       (5 ms + 0.2 % late) the guest IRQ comes from time and C runs on.
   (ii) Ring length: independent of the guest's block (the 40h comes before
       any 48h).  Every write is placed at C % len and split at the wrap;
       the card's DSP counts its own bytes, so the 8237's terminal count at
       the wrap is not a block end.  NOT PROVEN: stage 7 used len = 8 blocks;
       a wrap in the middle of a card block is new.
   (iii) Single cycle (14h, 74h..., C0h): the card takes exactly n bytes, so
       the transfer's bytes go at C .. C+n-1 and C ends at exactly s0+n
       (the count is exact; only a D0h or a reset can move it by one byte).
       Auto-init (1Ch, 90h, C4h...): block n from 48h; the guest's buffer is
       read through its 8237 state and fed half a ring ahead, re-read every
       tick so a refill the guest makes after an IRQ reaches the host ring
       before the card gets there.  Doom/DMX on SB 2.0: 1Ch (a guess; both
       are covered).
   (iv) A new 40h mid-session changes only the rate the position runs at:
       no re-arm.
   (v) A guest that starts playback with no 40h first: the arm happens at its
       start command, before the command's last byte reaches the card (the
       old path, behind the same gates), counted as a late arm.
   (vi) A DSP reset mid-play does not withdraw a raised DREQ (PicoGUS
       v4.1.1); with the channel live that one request is simply served.
       The transfer ends, the ring stays armed, and silence is written over
       the ring around C so the next transfer starts clean.
   (vii) Exit: DAh (auto-init) and wait for the card's block-end IRQ by mixer
       82h (at most one block + 50 ms), or a DSP reset + 2 ms; the last card
       access before the finish is a read; then the finish (the backend's
       gate: one timed raw config read, FINISH only if it is fast).
   (viii) Silence costs nothing: the ring is live, the card asks for nothing
       while it is idle. */

#define SES_RING_DEFAULT 32768u
#define SES_FF_MAX 64u         /* mixer 82h read FFh so often in a row: it is not there */
#define SES_IRQ_WIN_US 3000u   /* read mixer 82h from this long before a block end */
#define SES_LOOK_US 8000u /* sb_hold: an acknowledged IRQ the guest has not looked for; DMX's timer runs every 7.1 ms */
#define SES_LOOK_LATE_US 4500u /* ... when the guest is behind */
#define SES_IRQ_LATE_US 5000u  /* no card IRQ by this long after it: raise from time */
#define SES_RESET_BACK_US 20000u /* after a reset, silence this far behind C too */
/* Feed (2026-12-13, Doom on the simulated card): the old feed ran half a
   ring ahead every 4 ms.  Doom/DMX's auto-init buffer is small, so every
   refill changed every copy of it in that half ring (184 MB of host-buffer
   writes in 200 s), and a refill made just ahead of the card reached the
   ring up to 4 ms late (313 bursts of wrong bytes, each about 1 ms into a
   block).  Now: every tick and at the guest's IRQ acknowledge, and only
   SES_LEAD_US (at least one guest buffer) ahead for auto-init.  Single
   cycle data does not change: half a ring ahead, written once. */
#define SES_FEED_US 0u
/* The guest's view of an auto-init transfer (its 8237 position, its block
   IRQs, where its data goes in the ring) runs this far behind the card,
   at most half a block.  Doom/DMX rewrites its buffer from about 1 ms ahead
   of the 8237 position at each IRQ (2026-12-13, simulated card: every wrong
   burst began 12 bytes into a block).  A real SB fetches each byte as it
   plays it; the bridge sees the card's block end up to a tick late, the
   guest's ISR runs in the next emulated ms, and its data reaches the ring
   at the next tick or acknowledge.  The lag covers that.  The first lag
   bytes of a transfer are silence; at a stop (DAh, reset) the guest's last
   lag bytes are not played. */
#define SES_LAG_US 6000u
#define SES_LEAD_US 40000u

static int ses_mode(const isa8888_bridge *br) {
  return br->cfg.card == ISA8888_CARD_SB && br->cfg.sb_ring && br->be.ddma_arm_ring &&
         br->dma_ok && br->cfg.dma >= 0;
}

static uint64_t ses_bytes_for(uint64_t us, uint32_t rate) {
  return (us * rate) / 1000000u;
}

#define SES_STEER_MIN_US 1000000u    /* fresh anchors at least this far apart */
#define SES_STEER_SPAN_US 20000000u  /* the reference moves on after this span */
#define SES_STEER_MAX_PPM 5000       /* +-0.5 % */

static void ses_apply_steer(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  int64_t m = (int64_t)z->model_m;
  m += m * (int64_t)z->steer_ppm / 1000000;
  z->rate_m = m > 0 ? (uint64_t)m : 1u;
  z->rate = (uint32_t)(z->rate_m / 1000u);
  if (!z->rate)
    z->rate = 1;
}

/* The position clock's rate for a nominal (time constant or DSP) rate.
   sb_clock_steer: PicoGUS v4.1.1 (sbdsp.cpp, read, not measured): a transfer
   driven by the time constant takes one frame per interval = (256 - tc) us,
   twice that for an SB Pro stereo frame (mixer 0Eh bit 1 at the start), but
   the card's intake follows its 44.1 kHz output resampler, which advances by
   rateratio = ((1000000 / interval) << 12) / 44100 (integer) per output
   sample: rateratio x 44100 / 4096 frames a second.  Anything else (ADPCM,
   SB16 commands, no 40h yet) keeps the nominal rate. */
static void ses_set_rate(isa8888_bridge *br, uint32_t nominal) {
  sb_ses *z = &br->ses;
  uint64_t m = (uint64_t)nominal * 1000u;
  if (br->cfg.sb_clock_steer && z->cmd8 && z->div <= 1u && br->sb_tc_prev && nominal == br->sb_tc_rate) {
    uint32_t tc = (uint32_t)br->sb_tc_prev - 1u, iv = (256u - tc) << (z->st ? 1 : 0);
    uint32_t fr = iv ? 1000000u / iv : 0u, rr = (uint32_t)(((uint64_t)fr << 12) / 44100u);
    uint64_t fw = (uint64_t)rr * 44100u * 1000u * (z->st ? 2u : 1u) / 4096u;
    if (fw)
      m = fw;
  } else if (br->cfg.sb_clock_steer && !z->cmd8 && br->sb16_rate && nominal % br->sb16_rate == 0u) {
    /* SB16 41h (2026-12-14, from source, NOT YET MEASURED): sample_rate
       drives rateratio = (sample_rate << 12) / 44100 directly (sbdsp.cpp
       sbdsp_set_dma_interval); nominal / rate = bytes a frame */
    uint32_t bpf = nominal / br->sb16_rate, rr = (uint32_t)(((uint64_t)br->sb16_rate << 12) / 44100u);
    uint64_t fw = (uint64_t)rr * 44100u * 1000u * bpf / 4096u;
    if (fw)
      m = fw;
  }
  z->model_m = m;
  if (nominal)
    br->stats.sb_clock_model_ppm = (int32_t)((int64_t)(m * 1000u / nominal) - 1000000);
  ses_apply_steer(br);
}

/* sb_clock_steer: a fresh card IRQ (the card at block end abs, polled every
   tick since the last anchor): measure the card's rate against the reference
   anchor and steer the clock (EWMA 1/4, clamped).  Called after the anchor
   moved to (abs, now), so the new rate makes no jump. */
static void ses_steer(isa8888_bridge *br, uint64_t abs, uint64_t now) {
  sb_ses *z = &br->ses;
  int64_t ppm;
  if (!z->f_valid || abs <= z->f_pos || now <= z->f_t) {
    z->f_valid = 1;
    z->f_pos = abs;
    z->f_t = now;
    return;
  }
  if (now - z->f_t < SES_STEER_MIN_US || !z->model_m)
    return;
  ppm = (int64_t)((abs - z->f_pos) * 1000000000ull / (now - z->f_t) * 1000000ull / z->model_m) - 1000000;
  if (ppm > SES_STEER_MAX_PPM) ppm = SES_STEER_MAX_PPM;
  if (ppm < -SES_STEER_MAX_PPM) ppm = -SES_STEER_MAX_PPM;
  z->steer_ppm += (int32_t)((ppm - z->steer_ppm) / 4);
  ses_apply_steer(br);
  br->stats.sb_clock_steer_ppm = z->steer_ppm;
  br->stats.sb_clock_steer_updates++;
  if (now - z->f_t >= SES_STEER_SPAN_US) {
    z->f_pos = abs;
    z->f_t = now;
  }
}

/* Card bytes taken from the ring by host time `now`. */
static uint64_t ses_card_bytes(const isa8888_bridge *br, uint64_t now) {
  const sb_ses *z = &br->ses;
  uint64_t c = z->c_base;
  if (z->clocking && now > z->t_anchor)
    c += ((now - z->t_anchor) * z->rate_m) / 1000000000u;
  if (z->xfer) {
    /* the card stops by itself at the end of a single cycle, and at the
       next block end after DAh */
    uint64_t stop = (!z->autoinit) ? z->s0b + z->n
                  : z->exit_auto ? z->s0b + (uint64_t)(z->card_n + 1u) * z->n : 0;
    if (stop && c > stop)
      c = stop;
  }
  return c;
}

static void ses_freeze(isa8888_bridge *br, uint64_t now) {
  sb_ses *z = &br->ses;
  z->c_base = ses_card_bytes(br, now);
  if (ses_cch(br) >= 4u)
    z->c_base &= ~1ull; /* the card takes words */
  z->t_anchor = now;
  z->unsure = 0;
  z->clocking = 0;
  z->f_valid = 0; /* steering: the card stops or changes rate here */
}

/* Where the ring has the byte that the card takes at position abs. */
static uint32_t ses_slot(const sb_ses *z, uint64_t abs) {
  return (uint32_t)((abs + z->len - z->ring0 % z->len) % z->len);
}

/* Write n bytes at card position abs (mod len), only what differs from the
   host copy, one host-buffer write per changed span on each side of the wrap. */
static void ses_put(isa8888_bridge *br, uint64_t abs, const uint8_t *d, uint32_t n) {
  sb_ses *z = &br->ses;
  while (n) {
    uint32_t pos = ses_slot(z, abs), chunk = z->len - pos, first = 0, last;
    if (chunk > n)
      chunk = n;
    while (first < chunk && d[first] == br->shadow[pos + first])
      first++;
    if (first < chunk) {
      last = chunk - 1;
      while (d[last] == br->shadow[pos + last])
        last--;
      uint64_t t0 = br->be.now_us(br->be.ctx);
      int rc = br->be.dma_write(br->be.ctx, pos + first, d + first, last - first + 1);
      tr_add(br, 'M', pos + first, last - first + 1, t0, br->be.now_us(br->be.ctx) - t0);
      if (rc == 0) {
        memcpy(br->shadow + pos + first, d + first, last - first + 1);
        br->stats.sb_ring_writes++;
      }
    }
    abs += chunk;
    d += chunk;
    n -= chunk;
  }
}

/* The bytes for ring positions c .. c+w-1 (card positions). */
static void ses_fill(isa8888_bridge *br, uint64_t c, uint8_t *buf, uint32_t w) {
  sb_ses *z = &br->ses;
  uint32_t off = 0;
  if (z->xfer && !z->masked) {
    /* transfer byte at ring position c (negative: the lag's silence) */
    int64_t a = (int64_t)c - (int64_t)(z->s0 + z->lag), lim = a + (int64_t)w;
    int64_t first = a < (int64_t)z->map_j0 ? (int64_t)z->map_j0 : a;
    if (!z->autoinit && lim > (int64_t)z->n)
      lim = (int64_t)z->n;
    if (first > a) {
      uint64_t sil = (uint64_t)(first - a);
      off = sil > w ? w : (uint32_t)sil;
      memset(buf, 0x80, off);
    }
    if (first < lim && off < w) {
      uint32_t m = (uint32_t)(lim - first);
      stream_read(br, &z->map, (uint32_t)(first - (int64_t)z->map_j0), buf + off, m);
      off += m;
    }
  }
  if (off < w)
    memset(buf + off, 0x80, w - off);
}

/* Single cycle over a looping 8237 (2026-12-13, Scream Tracker 3 and Second
   Reality on SB 2.0): 14h with a length of 65001 bytes while the guest's
   8237 runs auto-init over a small buffer (1024 / 4096 bytes).  The 8237
   loops the buffer by itself, the DSP's IRQ comes once per 65001 bytes, and
   the program follows the 8237's position, mixing into the part it has just
   passed.  The data keeps changing as in auto-init, so it is fed like
   auto-init (a lead ahead, re-read every call), not half a ring at once,
   which would put up to 16 stale laps of the small buffer in the ring. */
static int ses_sc_loop(const sb_ses *z) {
  return !z->autoinit && !z->masked && z->map.autoinit && z->n > z->map.base_len;
}

/* What the card will take next.  Single cycle: half a ring (the data does
   not change, so each byte is written once).  Auto-init: the guest's data
   from c to fed_to, re-read every call (only changed bytes are written);
   fed_to moves on in steps of one lead (at least SES_LEAD_US and one guest
   buffer), and beyond it silence, also in large steps, so a stalled
   emulator leaves the card on silence, not on a lap of old ring data.
   Host-buffer writes: one per guest refill plus about two per lead of
   playing time. */
static void ses_feed(isa8888_bridge *br, uint64_t c) {
  sb_ses *z = &br->ses;
  uint32_t half = z->len / 2u, w;
  uint64_t lead = half;
  uint8_t *buf = br->scratch;
  if (z->xfer && (z->autoinit || ses_sc_loop(z))) {
    if (!z->autoinit && !z->sc_counted) {
      z->sc_counted = 1;
      br->stats.sb_ses_sc_loop++;
    }
    lead = ses_bytes_for(SES_LEAD_US, z->rate ? z->rate : 22050u);
    if (!z->masked && lead < z->map.base_len)
      lead = z->map.base_len;
    if (lead < 64u)
      lead = 64u;
    if (lead > half / 2u)
      lead = half / 2u;
  }
  if (z->fed_to < c)
    z->fed_to = c;
  if (z->fed_to < c + lead)
    z->fed_to = c + 2u * lead;
  if (z->fed_to > c + half)
    z->fed_to = c + half;
  {
    uint64_t from = c;
    if (br->cfg.sb_lag_final && z->xfer && z->lag) {
      if (z->final_to > c)
        from = z->final_to < z->fed_to ? z->final_to : z->fed_to;
      z->final_to = z->s0 + z->lag + z->reported;
    }
    w = (uint32_t)(z->fed_to - from);
    ses_fill(br, from, buf, w);
    ses_put(br, from, buf, w);
    w = (uint32_t)(z->fed_to - c);
  }
  if (w < half) {
    uint64_t to = z->fed_to + 4u * lead;
    if (to > c + half + half / 2u)
      to = c + half + half / 2u;
    if (z->sil_to < z->fed_to)
      z->sil_to = z->fed_to;
    if (z->sil_to < z->fed_to + lead && to > z->sil_to) {
      memset(buf, 0x80, (size_t)(to - z->sil_to));
      ses_put(br, z->sil_to, buf, (uint32_t)(to - z->sil_to));
      z->sil_to = to;
    }
  }
}

/* Emulated 8237: the guest sees the transfer move as the card takes it. */
/* cfg.sb_tap: transfer bytes from..to-1 as a real 8237 would deliver them
   now, the same mapping ses_fill uses (masked or before the map: silence). */
static void ses_tap(isa8888_bridge *br, uint64_t from, uint64_t to) {
  sb_ses *z = &br->ses;
  if (to - from > 0x10000u)
    from = to - 0x10000u;
  if (from != z->tap_to || z->tap_to - z->tap_from > 0x10000u)
    z->tap_from = from;
  while (from < to) {
    uint32_t i = (uint32_t)(from & 0xFFFFu), m = 0x10000u - i;
    uint8_t *d = br->tap + i;
    if ((uint64_t)m > to - from)
      m = (uint32_t)(to - from);
    if (z->masked || from < z->map_j0 || (!z->autoinit && from >= z->n)) {
      uint64_t e = z->masked ? to : from < z->map_j0 ? z->map_j0 : to;
      if ((uint64_t)m > e - from)
        m = (uint32_t)(e - from);
      memset(d, 0x80, m);
    } else {
      if (!z->autoinit && (uint64_t)m > z->n - from)
        m = (uint32_t)(z->n - from);
      stream_read(br, &z->map, (uint32_t)(from - z->map_j0), d, m);
    }
    from += m;
  }
  z->tap_to = to;
  if (z->tap_to - z->tap_from > 0x10000u)
    z->tap_from = z->tap_to - 0x10000u;
}

/* Doom's sound code looks at its 8237 from a timer and mixes the block after
   the one that plays.  When it comes more than a block late it skips one, and
   the card plays what stood there a lap ago (2026-12-26, a GUS next to the
   Sound Blaster: the timer waits for the GUS).  So the guest's 8237 goes no
   further than the middle of the block after the one it saw last, as long as
   the lag, less one block, covers it.  (Not to its end: from the last byte of
   a block DMX takes the next one as playing.)  A guest that has not looked for
   twice the lag mixes nothing: no hold. */
static int ses_holding(const isa8888_bridge *br) {
  const sb_ses *z = &br->ses;
  return br->cfg.sb_hold && z->looks && z->autoinit && z->n && z->lag > z->n;
}
static uint64_t ses_hold(isa8888_bridge *br, uint64_t k) {
  sb_ses *z = &br->ses;
  uint64_t v, lo;
  if (!ses_holding(br))
    return k;
  if (k > z->looked_k + 2u * z->lag) {
    z->looks = 0;
    return k;
  }
  v = (z->looked / z->n + 1u) * z->n + z->n / 2u;
  if (k <= v)
    return k;
  lo = k - (z->lag - z->n);
  if (k > z->lag - z->n && v < lo) {
    v = lo;
    if (z->full_for != z->irq_n + 1u) {
      z->full_for = z->irq_n + 1u;
      br->stats.sb_hold_full++;
    }
  }
  return v;
}
void isa8888_sb_guest_looks(isa8888_bridge *br) {
  br->ses.t_unlooked = 0;
  br->ses.looks = 1;
  br->ses.looked = br->ses.reported;
  br->ses.looked_k = ses_card_bytes(br, br->be.now_us(br->be.ctx)) - br->ses.s0;
}

static void ses_account(isa8888_bridge *br, uint64_t k) {
  sb_ses *z = &br->ses;
  if (ses_gch(br) >= 4u)
    k -= k & 1u; /* that 8237 moves by words */
  if (k <= z->reported)
    return;
  if (br->tap && z->xfer)
    ses_tap(br, z->reported, k);
  if (k - z->reported > 0x10000000u)
    z->reported = k - 0x10000000u;
  dma_advance(br, (uint32_t)(k - z->reported));
  z->reported = k;
}

/* Mixer 82h (interrupt status), bit 0 = the card's 8-bit IRQ.  Read only
   (2026-12-13): the index 82h is written to the card once while it is not
   asking for data (ses_mix_prime); the PicoGUS keeps the index until 2x4 is
   written again and a 2x5 read has no side effect (sbdsp.cpp).  If the
   card's index is not 82h (the game wrote its own) and the card is in a
   transfer, no poll: returns 1 and the block end comes from time. */
static int ses_live(const isa8888_bridge *br) { return br->ses.on && br->ses.xfer && !br->ses.paused; }
/* AdLib/OPL ports in SB mode (see sb_read) */
static int sb_is_opl(uint16_t port) { return port >= 0x388u && port <= 0x38Bu; }

static void ses_mix_prime(isa8888_bridge *br) {
  uint8_t gio = br->guest_io;
  if (br->sb_card_mix_idx == 0x82 || br->dead || ses_live(br) ||
      !map_port(br, (uint16_t)(br->cfg.base + 4), NULL))
    return;
  br->guest_io = 0; /* the bridge's own write, also inside a guest access */
  raw_write(br, (uint16_t)(br->cfg.base + 4), 0x82);
  br->guest_io = gio;
}

/* sb_mixer_restore (2026-12-14, DOSBox-X default on, proven on the card): right after a game access to
   2x5 while the card is in a transfer, the card's index back to 82h.  One
   write of 2x4 (no side effect in the PicoGUS: sbdsp.cpp keeps the index
   until the next 2x4 write; reading 82h does not acknowledge), followed by
   raw_write's read of base+0 like every card write while the ring is armed.
   NEW ON THE CARD: a bridge-originated card write while the card asks for
   data. */
static void sb_mix_restore(isa8888_bridge *br) {
  uint8_t gio = br->guest_io;
  if (!br->cfg.sb_mixer_restore || br->sb_card_mix_idx == 0x82 || br->dead || !ses_live(br) ||
      !map_port(br, (uint16_t)(br->cfg.base + 4), NULL))
    return;
  br->stats.sb_mix_restores++;
  br->guest_io = 0;
  br->mix_restoring = 1;
  raw_write(br, (uint16_t)(br->cfg.base + 4), 0x82);
  br->mix_restoring = 0;
  br->guest_io = gio;
}

static int ses_mixer82(isa8888_bridge *br, uint8_t *m) {
  uint16_t ip = (uint16_t)(br->cfg.base + 4), dp = (uint16_t)(br->cfg.base + 5);
  if (!map_port(br, ip, NULL) || !map_port(br, dp, NULL))
    return -1;
  if (br->sb_card_mix_idx != 0x82) {
    if (ses_live(br)) {
      br->stats.sb_mixer_skipped++;
      return 1;
    }
    ses_mix_prime(br);
  }
  *m = raw_read(br, dp);
  br->stats.sb_mixer_polls++;
  if (br->ses.xfer)
    br->ses.x_polls++;
  return br->dead ? -1 : 0;
}

static int ses_may_arm(isa8888_bridge *br) {
  return !br->be.ring_ready || br->be.ring_ready(br->be.ctx);
}

static int ses_ring_arm(isa8888_bridge *br, uint32_t n, int late) {
  if (br->dead || br->armed)
    return -1;
  memset(br->scratch, 0x80, n);
  if (br->be.dma_write(br->be.ctx, 0, br->scratch, n) != 0) {
    logf_(br, ISA8888_LOG_ERROR, "SB ring: host DMA buffer write of %u bytes failed: "
          "no session ring, no DMA sound", (unsigned)n);
    br->dead = 1;
    return -1;
  }
  memcpy(br->shadow, br->scratch, n);
  if (r6_guard(br, late ? "session ring arm (late)" : "session ring arm") != 0)
    return -1;
  tr_add(br, 'A', 1, n, br->be.now_us(br->be.ctx), 0);
  if (br->be.ddma_arm_ring(br->be.ctx, ses_cch(br), n) != 0) {
    logf_(br, ISA8888_LOG_ERROR, "SB ring: the session arm failed (ch %d, %u bytes; a slow "
          "gate read refuses it): no more card access. Close DOSBox-X; power the PC off "
          "before using the card again.", (int)ses_cch(br), (unsigned)n);
    br->dead = 1;
    return -1;
  }
  br->armed = 1;
  br->stats.ddma_arms++;
  br->stats.sb_ring_arms++;
  return 0;
}

static int ses_arm(isa8888_bridge *br, int late, uint8_t cmd) {
  sb_ses *z = &br->ses;
  uint32_t n = br->cfg.sb_ring_len ? br->cfg.sb_ring_len : SES_RING_DEFAULT;
  int away = !ses_may_arm(br);
  if (n > br->buf_size)
    n = br->buf_size;
  if (n < 4096u)
    n = 4096u;
  if (br->dead || (!away && ses_ring_arm(br, n, late) != 0))
    return -1;
  memset(z, 0, sizeof(*z));
  z->on = 1;
  z->away = away; /* the other card has the DMA: the start command will wait for it */
  z->len = n;
  z->t_anchor = br->be.now_us(br->be.ctx);
  z->t_busy = z->t_anchor;
  z->unsure = 0;
  z->card_irq = !br->cfg.sb_irq_time;
  ses_mix_prime(br); /* no transfer yet: the one mixer index write for read-only polls */
  if (away)
    return 0;
  if (late) {
    br->stats.sb_late_arms++;
    logf_(br, ISA8888_LOG_WARN, "SB ring: LATE arm at DSP %02Xh (no 40h time constant came "
          "first): %u-byte ring on channel %d armed before the command's last byte; no DDMA "
          "call after this until exit%s%s", cmd, (unsigned)n, (int)ses_cch(br),
          br->be.ddma_ring_path ? "; " : "",
          br->be.ddma_ring_path ? br->be.ddma_ring_path(br->be.ctx) : "");
  } else if (br->d16) {
    logf_(br, ISA8888_LOG_INFO, "SB ring: armed once before the start command %02Xh: %u-byte ring on "
          "channel %d; armed anew when the game changes between 8 and 16 bits%s%s", cmd, (unsigned)n,
          (int)ses_cch(br), br->be.ddma_ring_path ? "; " : "",
          br->be.ddma_ring_path ? br->be.ddma_ring_path(br->be.ctx) : "");
  } else if (br->ses_arm_by == 0x41 || br->ses_arm_by == 0x42) {
    /* 2026-12-14 (Doom on the SB16 card: the line said "time constant (40h 11)") */
    logf_(br, ISA8888_LOG_INFO, "SB ring: armed once for the session after the guest's SB16 "
          "rate (%02Xh %u Hz): %u-byte ring on channel %d, guard read + gate first; no DDMA "
          "call after this until exit%s%s", br->ses_arm_by, (unsigned)br->sb16_rate, (unsigned)n, (int)ses_cch(br),
          br->be.ddma_ring_path ? "; " : "",
          br->be.ddma_ring_path ? br->be.ddma_ring_path(br->be.ctx) : "");
  } else {
    logf_(br, ISA8888_LOG_INFO, "SB ring: armed once for the session after the guest's time "
          "constant (40h %02X): %u-byte ring on channel %d, guard read + gate first; no DDMA "
          "call after this until exit%s%s", cmd, (unsigned)n, (int)ses_cch(br),
          br->be.ddma_ring_path ? "; " : "",
          br->be.ddma_ring_path ? br->be.ddma_ring_path(br->be.ctx) : "");
  }
  return 0;
}

/* The card's block end card_n + 1: by its IRQ (exact: re-anchor) or by time. */
static void ses_card_end(isa8888_bridge *br, uint64_t now, int card) {
  sb_ses *z = &br->ses;
  uint64_t b = (uint64_t)(z->card_n + 1u) * z->n;
  if (card) {
    /* The mixer bit says "at least one block end since the last ack", not
       which one: after an emulator stall several card IRQs merge into one.
       If the bridge has run and polled every tick since the last anchor,
       the IRQ is fresh: the card is at a block end, the one nearest the
       clock's estimate and never before b (the snap; it pulls back an
       estimate that ran ahead of the card, and steps over a block end whose
       IRQ the guest's ack cleared before the bridge saw it).  If not (a stall,
       or polls held back while the guest had not acknowledged), the IRQ may
       be old: the card is at the clock's estimate, never before b, and every
       block end up to it is counted, so the guest gets all of them.
       A first version kept the estimate whenever it was past the poll
       window, so an estimate that once ran ahead was never corrected (the
       sim showed the guest 400 bytes ahead); a second bounded the position
       by the last clear mixer read, but the guest's ack can clear the bit
       of a block end it never saw (2026-12-13). */
    uint64_t e = ses_card_bytes(br, now) - z->s0b;
    int fresh = !z->unsure;
    uint64_t pos = e < b ? b : z->unsure ? e : ((e + z->n / 2u) / z->n) * z->n;
    if (pos < b)
      pos = b;
    uint64_t latest = (pos / z->n) * z->n;
    if (latest > b) {
      /* sb_clock_steer: the clock's own gain (a run of unsure IRQs, the card
         slower than the clock) is not a lost block end: count one as merged
         only when the estimate is more than a block plus the late window past
         the expected one (an emulator stall of over a block) */
      /* ... and only when the clock may have gained that much since its last
         sure anchor (the start, a fresh IRQ) at up to SES_STEER_MAX_PPM: after
         a real emulator stall with fresh IRQs before it, the clock is right
         and the block end was lost (counted as before) */
      uint64_t lw = ses_bytes_for(SES_IRQ_LATE_US, z->rate) + 1u;
      uint64_t gain = ((now - z->t_sure) * (uint64_t)z->rate / 1000000u) * SES_STEER_MAX_PPM / 1000000u;
      if (br->cfg.sb_clock_steer && e - b <= (uint64_t)z->n + lw && gain + lw >= e - b) {
        br->stats.sb_irq_merge_held++;
        pos = b;
      } else {
        br->stats.sb_irq_merged += (uint32_t)((latest - b) / z->n);
        b = latest;
      }
    }
    z->card_n = (uint32_t)(b / z->n);
    {
      int64_t d = (int64_t)e - (int64_t)b;
      int32_t d32 = d > 0x7FFFFFFF ? 0x7FFFFFFF : d < -0x7FFFFFFF ? -0x7FFFFFFF : (int32_t)d;
      if (br->stats.sb_irq_card == 0 || d32 < br->stats.sb_irq_err_min)
        br->stats.sb_irq_err_min = d32;
      if (br->stats.sb_irq_card == 0 || d32 > br->stats.sb_irq_err_max)
        br->stats.sb_irq_err_max = d32;
      if (z->unsure)
        br->stats.sb_irq_late++;
      else {
        /* fresh IRQs only: the clock against the card; after a held poll d
           is mostly how long the poll waited for the guest's ack */
        if (br->stats.sb_irq_card == br->stats.sb_irq_late || d32 < br->stats.sb_irq_fresh_min)
          br->stats.sb_irq_fresh_min = d32;
        if (br->stats.sb_irq_card == br->stats.sb_irq_late || d32 > br->stats.sb_irq_fresh_max)
          br->stats.sb_irq_fresh_max = d32;
      }
    }
    z->c_base = z->s0b + pos;
    z->t_anchor = now;
    if (fresh)
      z->t_sure = now;
    z->unsure = 0;
    br->stats.sb_irq_card++;
    if (br->cfg.sb_clock_steer && fresh && z->autoinit && !z->exit_auto)
      ses_steer(br, z->s0b + pos, now);
  } else {
    z->card_n++;
    br->stats.sb_irq_timed++;
  }
  if (!z->autoinit || z->exit_auto) {
    /* the card has stopped at this block end */
    z->c_base = z->s0b + b;
    z->t_anchor = now;
    z->clocking = 0;
    /* 2026-12-14: a high-speed single cycle (91h) is over: a real DSP takes
       commands again (and the PicoGUS never locked them out), so the
       bridge parses the next ones (Second Reality sends 91h again at each
       IRQ; before, the latch held until a DSP reset and the next 91h
       started nothing on the bridge's side) */
    if (!z->autoinit)
      br->dsp_highspeed = 0;
  }
}

/* One line per transfer (first 20) when it ends: how it ended and what the
   bridge knew of it.  The guest's 8237 count is DOSBox-X's emulated one
   (host memory, no card or driver access). */
static void ses_xfer_report(isa8888_bridge *br, const char *how, uint64_t now) {
  sb_ses *z = &br->ses;
  isa8888_dma_state st;
  int moved = -1;
  if (z->x_reported || br->stats.sb_ses_starts > 20u)
    return;
  z->x_reported = 1;
  if (br->host.dma_get(br->host.ctx, ses_gch(br), &st) == 0)
    moved = st.cur_count != z->x_gcnt0;
  logf_(br, ISA8888_LOG_INFO, "SB ring: transfer %u ended (%s): clock %s, at %llu of %u bytes; %u mixer 82h polls; "
        "%u card IRQs, %u timed; guest channel %s at the start%s, its 8237 count %s",
        (unsigned)br->stats.sb_ses_starts, how, z->x_clk ? "started" : "NEVER started",
        (unsigned long long)(ses_card_bytes(br, now) - z->s0b), (unsigned)z->n, (unsigned)z->x_polls,
        (unsigned)z->card_n, (unsigned)br->stats.sb_irq_timed, z->x_masked0 ? "masked" : "unmasked",
        z->x_masked0 ? (z->x_unmasked ? ", unmasked later" : ", never unmasked") : "",
        moved < 0 ? "unknown" : moved ? "moved" : "did NOT move");
}

/* The guest's block end irq_n + 1. */
static void ses_raise(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  uint64_t b = (uint64_t)(z->irq_n + 1u) * z->n;
  z->irq_n++;
  ses_account(br, z->s0b + b - z->s0);
  if (!z->clocking && z->irq_n >= z->card_n) {
    ses_xfer_report(br, "its end raised to the guest", br->be.now_us(br->be.ctx));
    z->xfer = 0; /* the card stopped at its block end: the transfer is over */
  }
  z->guest_acked = 0;
  irq_raise(br);
}

static void ses_start_clock(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  z->t_anchor = br->be.now_us(br->be.ctx);
  z->t_sure = z->t_anchor;
  z->unsure = 0;
  z->clocking = 1;
  z->x_clk = 1;
}

/* A DSP byte of the bridge's own, or one it kept. */
static void ses_dsp(isa8888_bridge *br, uint8_t v) {
  uint16_t p = (uint16_t)(br->cfg.base + SB_WRITE);
  uint8_t gio = br->guest_io;
  unsigned i;
  br->guest_io = 0;
  for (i = 0; i < 200u && (raw_read(br, p) & 0x80) && !br->dead; ++i)
    sb_wait_until(br, br->be.now_us(br->be.ctx) + 5u);
  raw_write(br, p, v);
  br->guest_io = gio;
}

#define SES_REST_US 2000000u  /* dma_wanted: an idle card gives the ring back after this */
#define SES_ENDS_US 2000u     /* ... a card that stops by itself so soon is not paused */
#define SES_WANT_US 50000u    /* ... unless the other card has waited so long */

#define SES_GO_US 12000u      /* ... from the pause to the finish: the last byte, and a rest on the bus (rule 6) */

/* The other card gets the DMA: the card is paused if it plays.  Not possible
   now: at the next tick again. */
static void ses_let_go(isa8888_bridge *br, uint64_t now) {
  sb_ses *z = &br->ses;
  int live = z->xfer && z->clocking && !z->paused;
  if (live) {
    int soon = br->dsp_reset_high;
    if (!z->autoinit || z->exit_auto) {
      uint64_t end = z->s0b + (z->autoinit ? (uint64_t)(z->card_n + 1u) * z->n : (uint64_t)z->n);
      soon = end - ses_card_bytes(br, now) < ses_bytes_for(SES_ENDS_US, z->rate) + 1u;
    }
    if (br->dsp_in_cmd || (soon && now - z->t_want < SES_WANT_US))
      return;
    ses_dsp(br, z->w16 ? 0xD5 : 0xD0);
    if (br->dead)
      return;
    ses_pause(br);
    z->away_play = 1;
    br->stats.sb_ring_pauses++;
  }
  z->away = z->going = 1;
  z->t_away = now;
}

static void ses_gone(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  if (r6_guard(br, "lending the DMA") != 0)
    return;
  z->exiting = 1; /* this finish is meant */
  ddma_finish(br);
  z->exiting = 0;
  z->going = 0;
  br->stats.sb_ring_rests++;
}

/* The ring again, from the byte that the card takes next, and what waited. */
static void ses_back(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  uint8_t held[sizeof(z->hold)];
  unsigned n = z->hold_n, i, final = 0;
  if (z->xfer && z->final_to > z->c_base)
    final = z->final_to - z->c_base > sizeof(z->keep) ? (unsigned)sizeof(z->keep) : (unsigned)(z->final_to - z->c_base);
  for (i = 0; i < final; ++i)
    z->keep[i] = br->shadow[ses_slot(z, z->c_base + i)];
  if (ses_ring_arm(br, z->len, 1) != 0)
    return;
  z->away = 0;
  z->ring0 = z->c_base;
  z->fed_to = z->sil_to = 0;
  ses_put(br, z->c_base, z->keep, final);
  z->t_busy = br->be.now_us(br->be.ctx);
  ses_mix_prime(br);
  ses_feed(br, z->c_base);
  if (z->away_play) {
    uint64_t ms = (z->t_busy - z->t_away) / 1000u;
    if (ms > br->stats.sb_ring_away_ms_max)
      br->stats.sb_ring_away_ms_max = (uint32_t)ms;
    z->away_play = 0;
    z->paused = 0;
    ses_dsp(br, z->w16 ? 0xD6 : 0xD4);
    ses_start_clock(br);
    z->unsure = 1; /* a block end just before the pause may not have been seen */
  }
  memcpy(held, z->hold, sizeof(held));
  z->hold_n = 0;
  if (n) {
    ses_dsp(br, held[0]); /* parsed when the game sent it */
    ses_start_clock(br);
  }
  for (i = 1; i < n; ++i)
    sb_write(br, (uint16_t)(br->cfg.base + SB_WRITE), held[i]);
}

static void ses_try_back(isa8888_bridge *br) {
  if (br->ses.away && !br->ses.going && (br->ses.away_play || br->ses.hold_n) && !br->dead && ses_may_arm(br))
    ses_back(br);
}

/* 1 = the ring is lent. */
static int ses_lend(isa8888_bridge *br, uint64_t now) {
  sb_ses *z = &br->ses;
  if (!z->away) {
    if (z->xfer && !z->paused)
      z->t_busy = now;
    if (br->be.dma_wanted(br->be.ctx)) {
      if (!z->t_want)
        z->t_want = now;
    } else {
      z->t_want = 0;
    }
    if (z->t_want || now - z->t_busy >= SES_REST_US)
      ses_let_go(br, now);
  } else if (z->going) {
    if (now - z->t_away >= SES_GO_US)
      ses_gone(br);
  } else {
    z->t_want = 0;
    ses_try_back(br);
  }
  return z->away;
}

static void ses_service(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  uint64_t now;
  if (!z->on || br->dead)
    return;
  now = br->be.now_us(br->be.ctx);
  if (br->be.dma_wanted) {
    if (ses_lend(br, now) || br->dead)
      return;
    now = br->be.now_us(br->be.ctx);
  }
  if (br->dsp_reset_high)
    return; /* between a reset's 1 and its 0: the card has stopped, and no block ends */
  if (z->t_svc && now - z->t_svc > 2000u)
    z->unsure = 1; /* the emulator was stopped: a card IRQ may have come meanwhile */
  z->t_svc = now;
  if (z->xfer && !z->paused) {
    uint64_t c = ses_card_bytes(br, now), k = c - z->s0b;
    uint64_t bc = (uint64_t)(z->card_n + 1u) * z->n, bg = (uint64_t)(z->irq_n + 1u) * z->n;
    uint64_t win = ses_bytes_for(SES_IRQ_WIN_US, z->rate) + 1u;
    uint64_t late = ses_bytes_for(SES_IRQ_LATE_US, z->rate) + bc / 500u + 1u;
    /* the card stops at its block end (single cycle, DAh): no lag left to run */
    uint64_t lag = 0u; /* the guest's view is the card's position; only the data is shifted */
    uint64_t kv = k > lag ? k - lag : 0u;
    if (ses_holding(br)) {
      uint64_t o = z->s0b - z->s0, h = ses_hold(br, k + o);
      if (h < bg + o) /* at a block end it waits for the IRQ, which moves it on */
        ses_account(br, h);
    } else
      ses_account(br, (kv < bg ? kv : bg - 1u) + (z->s0b - z->s0)); /* TC shows with the IRQ */
    /* sb_hold: the guest's late acknowledge cleared the card's IRQ for a block
       end that is well past; the clock knows it */
    if (z->clocking && ses_holding(br) && z->card_n == z->irq_n && k >= bc + win) {
      z->card_n = (uint32_t)((k - win) / z->n);
      z->unsure = 1;
      br->stats.sb_irq_clock++;
      bc = (uint64_t)(z->card_n + 1u) * z->n;
    }
    if (z->clocking && z->card_n == z->irq_n && k + win >= bc) {
      int seen = 0;
      if (z->card_irq && !(z->guest_acked || br->cfg.sb_self_ack))
        z->unsure = 1; /* no poll now: the IRQ, when seen, may be old */
      if (z->card_irq && (z->guest_acked || br->cfg.sb_self_ack)) {
        uint8_t m = 0;
        int mr = ses_mixer82(br, &m);
        if (mr < 0)
          return;
        if (mr > 0) {
          /* no read possible now: the timed end below covers this block */
          z->unsure = 1;
        } else if (m == 0xFF) {
          /* One such look says nothing (2026-12-29, a CT2230 on DOS: 31 good
             ones, then FFh, and every block end came 5 ms late from then on).
             Only a card that keeps saying it is given up. */
          z->unsure = 1;
          if (!br->stats.sb_mixer_ff++) {
            uint8_t idx = raw_read(br, (uint16_t)(br->cfg.base + 4)); /* no side effect */
            logf_(br, ISA8888_LOG_WARN, "SB ring: mixer 82h reads FFh after %u looks, its register number %02Xh",
                  (unsigned)br->stats.sb_mixer_polls - 1u, idx);
          }
          if (++z->ff >= SES_FF_MAX) {
            z->card_irq = 0;
            logf_(br, ISA8888_LOG_WARN, "SB ring: mixer 82h reads FFh: guest IRQs from time only");
          }
        } else if ((z->ff = 0, m & ses_ibit(br))) {
          if (z->stale) /* the card's IRQ for the block a timed raise covered */
            (void)raw_read(br, ses_ackport(br));
          else {
            if (br->cfg.sb_self_ack) { /* free the card for its next block now */
              (void)raw_read(br, ses_ackport(br));
              br->stats.sb_self_acks++;
            }
            ses_card_end(br, now, 1);
            seen = 1;
          }
        }
        z->stale = 0;
      }
      /* 2026-12-14 (Second Reality 91h on the card, black screen): the clock
         stops at the end of a single cycle (ses_card_bytes), so k never
         reached bc + late and a single-cycle end whose card IRQ was not seen
         never got its timed IRQ: the game waited forever.  The timed end
         uses the clock without that stop. */
      uint64_t kt = k;
      if (!z->autoinit && z->clocking && now > z->t_anchor)
        kt = z->c_base + ((now - z->t_anchor) * z->rate_m) / 1000000000u - z->s0b;
      if (!seen && kt >= bc + late) {
        ses_card_end(br, now, 0);
        z->stale = z->card_irq;
      }
      k = ses_card_bytes(br, now) - z->s0b;
    }
    /* sb_hold: the block's IRQ waits with the 8237 it belongs to, so that the
       guest looks once for each block */
    if (z->card_n > z->irq_n && (k >= bg + lag || !z->clocking)) {
      uint64_t o = z->s0b - z->s0;
      if (z->clocking && ses_hold(br, k + o) < bg + o) {
        if (z->held_for != z->irq_n + 1u) {
          z->held_for = z->irq_n + 1u;
          br->stats.sb_late_looks++;
        }
        if (k > bg && k - bg > br->stats.sb_hold_max)
          br->stats.sb_hold_max = (uint32_t)(k - bg);
      } else
        ses_raise(br);
    }
    /* sb_hold: DMX clears its "there was an IRQ" flag after it has mixed, so it
       loses one that comes while it mixes (2026-12-26, E1M1 in a firefight).
       It would look at the next IRQ only, and that one waits for its look:
       ask once more for the same block.  Sooner when another block waits: that
       IRQ came right after a look, so this one still makes DMX's next tick. */
    if (z->clocking && ses_holding(br) && z->guest_acked && z->t_unlooked &&
        now - z->t_unlooked >= (z->card_n > z->irq_n ? SES_LOOK_LATE_US : SES_LOOK_US)) {
      z->t_unlooked = 0;
      z->guest_acked = 0;
      br->stats.sb_irq_again++;
      irq_raise(br);
    }
  }
  if (!br->dead && now - z->t_feed >= SES_FEED_US) {
    z->t_feed = now;
    ses_feed(br, ses_card_bytes(br, now));
  }
}

static void ses_start(isa8888_bridge *br, int autoinit, uint32_t n, uint32_t rate) {
  sb_ses *z = &br->ses;
  isa8888_dma_state st;
  uint64_t now;
  if (!z->on && ses_arm(br, 1, br->dsp_cmd) != 0)
    return;
  now = br->be.now_us(br->be.ctx);
  if (z->xfer)
    ses_xfer_report(br, "replaced by a new start command", now);
  ses_freeze(br, now); /* a new command replaces a running transfer */
  if (rate == 0)
    rate = 11025;
  z->cmd8 = br->dsp_cmd < 0xB0;
  /* SB16 commands take the 41h rate as given: no time-constant divider */
  z->div = (z->cmd8 && br->sb_tc_rate && rate < br->sb_tc_rate) ? br->sb_tc_rate / rate : 1u;
  z->w16 = br->sb_w16_next ? 1 : 0;
  /* PicoGUS: stereo for a pre-SB16 8-bit transfer from mixer 0Eh bit 1 at
     the start, except the 1-byte transfer (forced mono, sbdsp.cpp) */
  z->st = z->cmd8 && z->div <= 1u && n > 1u && (br->sb_mix0e & 2u);
  ses_set_rate(br, rate);
  z->autoinit = autoinit;
  z->n = n;
  z->s0 = z->s0b = z->c_base;
  z->reported = 0;
  z->looks = 0;
  z->looked = z->looked_k = 0;
  z->t_unlooked = 0;
  z->held_for = z->full_for = 0;
  z->irq_n = 0;
  z->card_n = 0;
  z->fed_to = 0;
  z->sil_to = 0;
  z->final_to = 0;
  z->lag = autoinit ? (uint32_t)ses_bytes_for(br->cfg.sb_lag_us, rate) : 0u;
  z->exit_auto = 0;
  z->paused = 0;
  z->away_play = 0;
  z->map_j0 = 0;
  /* z->stale is kept (2026-12-14): when the last transfer ended by time, the
     card's own IRQ for it may still come; the first one seen in this
     transfer is acknowledged, not taken for this transfer's end (a single
     cycle's timed end comes about 8 ms after the clock's end anyway) */
  z->guest_acked = 1;
  z->gch = (unsigned)br->cfg.dma;
  if (z->w16 && br->cfg.dma16 >= 0 && (br->host.dma_get(br->host.ctx, z->gch, &st) != 0 || st.masked ||
      (br->host.dma_get(br->host.ctx, (unsigned)br->cfg.dma16, &st) == 0 && !st.masked)))
    z->gch = (unsigned)br->cfg.dma16; /* a game set to H1 has only the 8-bit channel unmasked */
  if (br->host.dma_get(br->host.ctx, z->gch, &st) == 0 && !st.masked &&
      dma_state_ok(br, &st)) {
    map_from_state(&z->map, &st);
    z->masked = 0;
  } else {
    z->masked = 1; /* fed silence until the guest unmasks */
  }
  if (z->lag > n) { /* one block (2026-12-13), or half of a buffer of many (2026-12-26) */
    uint32_t most = !z->masked && z->map.base_len >= 8u * n ? z->map.base_len / 2u : n;
    if (z->lag > most)
      z->lag = most;
  }
  if (z->w16)
    z->lag &= ~3u; /* whole frames */
  if (z->w16)
    br->stats.sb16_w16_starts++;
  if (z->w16 && ses_cch(br) >= 4u)
    br->stats.sb16_ch5_starts++;
  if (br->stats.sb_ses_starts++ < 20u)
    logf_(br, ISA8888_LOG_INFO, "SB ring: transfer %u: DSP %02Xh, %s, %u bytes%s at %u Hz; guest 8237 "
          "ch %d: %05Xh, %u bytes (now at +%u), %s%s; the card's DMA %u", (unsigned)br->stats.sb_ses_starts,
          br->dsp_cmd, autoinit ? "auto-init" : "single cycle", (unsigned)n,
          autoinit ? " a block" : "", (unsigned)rate, (int)ses_gch(br),
          (unsigned)(z->map.page_base + z->map.base_addr), (unsigned)z->map.base_len,
          (unsigned)(z->map.start_addr - z->map.base_addr), z->map.autoinit ? "auto-init" : "single",
          z->masked ? ", MASKED" : "", ses_cch(br));
  if (z->masked)
    br->stats.sb_ses_masked_start++;
  z->x_polls = 0;
  z->x_clk = 0;
  z->x_masked0 = z->masked;
  z->x_unmasked = 0;
  z->x_reported = 0;
  z->x_gcnt0 = br->host.dma_get(br->host.ctx, ses_gch(br), &st) == 0 ? st.cur_count : 0;
  z->sc_counted = 0;
  z->tap_from = z->tap_to = 0;
  z->xfer = 1;
  /* the first half ring of the transfer is in place before the card asks;
     the clock starts when the command's last byte lands (sb_write) */
  ses_feed(br, z->s0);
  br->sb_just_started = 1;
}

static void ses_pause(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  int was = z->clocking;
  if (!z->xfer || z->paused)
    return;
  ses_freeze(br, br->be.now_us(br->be.ctx));
  ses_account(br, z->c_base - z->s0);
  /* PicoGUS v4.1.1 (sbdsp.cpp, read, not measured): D0h keeps a raised DREQ
     until one more DACK; the live channel serves it, so the card has taken
     one more byte than it played. */
  if (was) {
    z->c_base += ses_cch(br) >= 4u ? 2u : 1u;
    z->s0b += ses_cch(br) >= 4u ? 2u : 1u;
    z->loose = 1;
    z->t_loose = z->t_anchor;
  }
  z->paused = 1;
}

static void ses_continue(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  if (!z->xfer || !z->paused)
    return;
  z->paused = 0;
  br->sb_just_started = 1; /* clock from when D4h lands */
}

static void ses_new_rate(isa8888_bridge *br, uint32_t tc_rate) {
  sb_ses *z = &br->ses;
  uint64_t now;
  if (!z->xfer)
    return;
  now = br->be.now_us(br->be.ctx);
  if (z->clocking) {
    ses_freeze(br, now);
    z->clocking = 1;
  }
  ses_set_rate(br, tc_rate / (z->div ? z->div : 1u));
}

static void ses_reset(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  uint64_t c, back;
  if (!z->on)
    return;
  z->away_play = 0;
  z->hold_n = 0;
  if (z->xfer) {
    int was = z->clocking && !z->paused;
    uint64_t now = br->be.now_us(br->be.ctx), at = now;
    /* The card stopped at the reset's write of 1 (PicoGUS v4.1.1 sbdsp.cpp
       1138-1148: sbdsp_dma_disable), not at the 0 that brings us here.
       2026-12-13 (Scream Tracker 3, sim): frozen at the 0, the bridge
       counted the bytes of the time between the two writes as played, and
       every later transfer sat that far ahead of the card: the card played
       the guest's stream 243 bytes (12 ms) behind its 8237 for the rest of
       the run (the byte compare called 70 % of it different).  Small while
       it stays under the program's lead; a stall between the two writes
       longer than the program's buffer would play old bytes. */
    if (br->t_reset_hi && br->t_reset_hi >= z->t_anchor && br->t_reset_hi <= now)
      at = br->t_reset_hi;
    ses_freeze(br, at);
    if (was)
      z->c_base += ses_cch(br) >= 4u ? 2u : 1u; /* the request a reset leaves raised, served by the live channel */
    if (was) {
      z->loose = 1;
      z->t_loose = now;
    }
    ses_xfer_report(br, "DSP reset", now);
    z->xfer = 0;
  }
  /* The card's position is known to a few ms here: silence around it so
     the next transfer does not start on old bytes. */
  c = z->c_base;
  back = ses_bytes_for(SES_RESET_BACK_US, z->rate ? z->rate : 22050u);
  if (back > c)
    back = c;
  if (back > z->len / 4u)
    back = z->len / 4u;
  memset(br->scratch, 0x80, z->len / 2u + (uint32_t)back);
  ses_put(br, c - back, br->scratch, z->len / 2u + (uint32_t)back);
}

static void ses_mask(isa8888_bridge *br, int masked) {
  sb_ses *z = &br->ses;
  isa8888_dma_state st;
  if (!z->xfer)
    return;
  if (masked) {
    z->masked = 1;
    return;
  }
  if (br->host.dma_get(br->host.ctx, ses_gch(br), &st) != 0 || st.masked ||
      !dma_state_ok(br, &st))
    return;
  map_from_state(&z->map, &st);
  {
    uint64_t c = ses_card_bytes(br, br->be.now_us(br->be.ctx));
    if (z->w16)
      c = z->s0 + ((c - z->s0 + 1u) & ~1ull); /* the guest's first word starts on a word */
    z->map_j0 = c - z->s0; /* the guest's position now */
    z->masked = 0;
    z->x_unmasked = 1;
    /* 2026-12-13 (unit test, Second Reality's masked 14h): the guest's data
       goes in at once, from where the card is, not at the next tick: a tick
       later the card had played 1 ms (20 bytes at 20 kHz) of silence in
       place of the stream's first bytes, and the whole transfer was 20 bytes
       off.  The silence already in the ring while masked is the bridge's
       stand-in for a real card waiting on its DREQ (it cannot mask the real
       channel mid-session), so the card's block end comes that much early. */
    z->fed_to = c;
    ses_feed(br, c);
  }
}

/* dma16: the first byte of a start command
   says which channel the card will ask on, and only one can be armed.  The byte
   has not reached the card yet, so a card that still plays is paused first.
   The ring is also armed anew before a 16-bit start when the card was stopped
   in the middle of a transfer: its place in the ring is then a few ms unsure,
   and a word or a stereo pair must not be split. */
static void ses_channel(isa8888_bridge *br, uint8_t c) {
  sb_ses *z = &br->ses;
  int w16 = c >= 0xB0 && c <= 0xBF, live;
  unsigned want = w16 && (br->sb_mix81 & 0x20u) ? (unsigned)br->cfg.dma16 : (unsigned)br->cfg.dma;
  switch (c) {
  case 0x14: case 0x16: case 0x17: case 0x1C: case 0x1F: case 0x74: case 0x75: case 0x76: case 0x77:
  case 0x7D: case 0x7F: case 0x90: case 0x91:
    break;
  default:
    if (c < 0xB0 || c > 0xCF || (c & 8u))
      return;
  }
  if (!br->d16) {
    if (!z->on || br->be.dma_wanted) /* that ring comes and goes with the other card's turns */
      return;
    want = (unsigned)br->cfg.dma;
  }
  if (!z->on) {
    br->card_ch = want;
    (void)ses_arm(br, 0, c);
    return;
  }
  if (want == ses_cch(br) && !(w16 && z->loose))
    return;
  if (z->away && !z->going) { /* nothing is armed: ses_back arms the new channel, and the start waits for it */
    br->card_ch = want;
    br->stats.sb16_ch_switches++;
    z->c_base = (z->c_base + 3u) & ~3ull;
    z->away_play = 0; /* the old transfer is not continued: it would ask on the other channel */
    z->loose = 0;
    return;
  }
  live = z->xfer && z->clocking && !z->paused;
  if (live) {
    ses_dsp(br, z->w16 ? 0xD5 : 0xD0);
    if (br->dead)
      return;
    ses_pause(br);
  }
  if (z->loose) { /* the last request is served by the live channel first */
    uint64_t t = z->t_loose + SES_GO_US;
    if (br->be.now_us(br->be.ctx) < t)
      sb_wait_until(br, t);
  }
  if (r6_guard(br, "changing the DMA channel") != 0)
    return;
  z->exiting = 1; /* this finish is meant */
  ddma_finish(br);
  z->exiting = 0;
  if (br->dead)
    return;
  if (br->stats.sb16_ch_switches++ < 8u)
    logf_(br, ISA8888_LOG_INFO, "SB ring: DMA %u finished, armed on DMA %u for DSP %02Xh (%s)", ses_cch(br), want, c,
          want == ses_cch(br) ? "a new start after a stop" : w16 ? "16 bits" : "8 bits");
  br->card_ch = want;
  z->c_base = (z->c_base + 3u) & ~3ull;
  if (z->away) { /* it was about to be lent: the other card's turn comes first */
    z->going = 0;
    z->away_play = 0;
    z->loose = 0;
    br->stats.sb_ring_rests++;
    return;
  }
  if (ses_ring_arm(br, z->len, 1) != 0)
    return;
  z->ring0 = z->c_base;
  z->fed_to = z->sil_to = 0;
  z->loose = 0;
  z->t_busy = br->be.now_us(br->be.ctx);
}

static void ses_exit(isa8888_bridge *br) {
  sb_ses *z = &br->ses;
  uint16_t base = br->cfg.base;
  if (!z->on)
    return;
  z->exiting = 1;
  if (br->dead || br->r6_block || (z->away && !z->going)) {
    br->armed = 0; /* leave it as it is: no more card access */
    z->on = 0;
    z->xfer = 0;
    return;
  }
  if (z->xfer && !z->paused && z->clocking) {
    int seen = 0;
    if (z->autoinit) {
      uint64_t t0, lim;
      uint8_t m = 0;
      unsigned i;
      if (!z->exit_auto) {
        for (i = 0; i < 64 && (raw_read(br, (uint16_t)(base + SB_WRITE)) & 0x80); ++i) {
        }
        raw_write(br, (uint16_t)(base + SB_WRITE), z->w16 ? 0xD9 : 0xDA); /* D9h: SB16 16-bit exit */
        z->exit_auto = 1;
      }
      t0 = br->be.now_us(br->be.ctx);
      lim = usec_for(z->n, z->rate) + 50000u;
      if (ses_mixer82(br, &m) == 0 && m != 0xFF && (m & ses_ibit(br)) && !z->guest_acked)
        (void)raw_read(br, ses_ackport(br)); /* the guest's unacknowledged one */
      while (!br->dead && m != 0xFF && br->be.now_us(br->be.ctx) - t0 < lim) {
        sb_wait_until(br, br->be.now_us(br->be.ctx) + 1000u);
        if (ses_mixer82(br, &m) != 0)
          break;
        if (m != 0xFF && (m & ses_ibit(br))) {
          seen = 1;
          break;
        }
      }
      if (seen)
        logf_(br, ISA8888_LOG_INFO, "SB ring exit: %s, block-end IRQ %u us later (mixer 82h = "
              "%02X): the card has stopped asking; finish", z->w16 ? "D9h" : "DAh", (unsigned)(br->be.now_us(br->be.ctx) - t0), m);
    }
    if (!seen && !br->dead) {
      uint16_t rp = (uint16_t)(base + SB_RESET);
      logf_(br, ISA8888_LOG_INFO, "SB ring exit: %s: DSP reset while the channel is live, %u us "
            "for its last request, read %04X, finish", z->autoinit ? "no block-end IRQ after DAh"
            : "single cycle still playing", SB_DRQ_SETTLE_US, (unsigned)(base + SB_WRITE));
      raw_write(br, rp, 0x01);
      sb_wait_until(br, br->be.now_us(br->be.ctx) + 10u);
      raw_write(br, rp, 0x00);
      sb_wait_until(br, br->be.now_us(br->be.ctx) + SB_DRQ_SETTLE_US);
      br->stats.sb_card_stops++;
      (void)raw_read(br, (uint16_t)(base + SB_WRITE));
    }
  } else if (!br->dead) {
    logf_(br, ISA8888_LOG_INFO, "SB ring exit: card idle: read %04X (the last card access before "
          "the finish is a read), finish", (unsigned)(base + SB_WRITE));
    (void)raw_read(br, (uint16_t)(base + SB_WRITE));
  }
  if (z->xfer)
    ses_xfer_report(br, "DOSBox-X exit", br->be.now_us(br->be.ctx));
  if (!br->dead && !br->r6_block)
    ddma_finish(br);
  else
    br->armed = 0;
  z->on = 0;
  z->xfer = 0;
  if (br->cfg.sb_mixer_0e_restore && (br->sb_mix0e & 2u) && !br->dead && !br->r6_block && !br->armed) {
    /* the card is idle and the channel finished: 0Eh back to mono, each
       write followed by a read; the acknowledge below stays the last access */
    uint8_t v = (uint8_t)(br->sb_mix0e & ~2u);
    raw_write(br, (uint16_t)(base + 4), 0x0E);
    (void)raw_read(br, base);
    raw_write(br, (uint16_t)(base + 5), v);
    (void)raw_read(br, base);
    raw_write(br, (uint16_t)(base + 4), 0x82);
    (void)raw_read(br, base);
    br->sb_mix0e = v;
    br->stats.sb_mix_0e_restored++;
    logf_(br, ISA8888_LOG_INFO, "SB ring exit: mixer 0Eh back to %02X (mono; the game had set stereo), card idle after the finish", (unsigned)v);
  }
  if (!br->dead)
    (void)raw_read(br, ses_ackport(br)); /* acknowledge the last block IRQ (2xFh after a 16-bit transfer) */
}

static void sb_start(isa8888_bridge *br, int autoinit, uint32_t bytes,
                     uint32_t rate, int silence) {
  sb_run *r = &br->run;
  if (r->active)
    sb_stop(br);
  if (br->dead || bytes == 0)
    return;
  if (!silence && ses_mode(br)) {
    ses_start(br, autoinit, bytes, rate);
    return;
  }
  if (rate == 0)
    rate = 11025; /* DSP default when the game never set a time constant */
  memset(r, 0, sizeof(*r));
  r->active = 1;
  r->autoinit = autoinit;
  r->silence = silence;
  r->block = bytes;
  r->rate = rate;
  if (silence) {
    r->t0 = br->be.now_us(br->be.ctx);
    br->sb_just_started = 1;
    return;
  }
  if (br->cfg.dma < 0 || !br->dma_ok) {
    warn_once(br, WARN_NO_DMA,
              "SB DMA playback requested but DMA is not available in the bridge");
    r->active = 0;
    return;
  }
  sb_arm_segment(br);
}

/* D0h.  The card stops after one more byte, which the still-live channel
   serves (rule 5): no finish here, ring or segment.  The clock stops. */
static void sb_pause(isa8888_bridge *br) {
  sb_run *r = &br->run;
  if (!r->active || r->paused || r->silence || r->stopping)
    return;
  if (!r->wait_unmask && !r->hold && br->armed) {
    uint32_t est = sb_estimate(br, br->be.now_us(br->be.ctx), NULL);
    if (!r->ring && est > r->seg_len)
      est = r->seg_len;
    sb_account(br, est);
  }
  r->paused = 1;
}

static void sb_continue(isa8888_bridge *br) {
  sb_run *r = &br->run;
  if (!r->active || !r->paused)
    return;
  r->paused = 0;
  /* The card asks again once D4h lands.  sb_arm_segment looks at the guest's
     channel: still masked -> silence hold (rule 5), else re-arm from the
     8237 shadow (the old segment's finish is safe: the card was idle). */
  if (r->ring && br->armed && !r->hold && !r->wait_unmask) {
    /* Resume the clock where the pause left the 8237 shadow. */
    r->t0 = br->be.now_us(br->be.ctx) -
            ((uint64_t)r->reported * 1000000u) / r->rate;
    return;
  }
  sb_arm_segment(br);
}

static uint32_t sb_tc_to_rate(uint8_t tc) { return 1000000u / (256u - tc); }

/* Called with a complete DSP command, before its last byte reaches the card,
   so the DDMA channel is armed before the card raises DREQ. */
static const char *ses_state(const isa8888_bridge *br) {
  const sb_ses *z = &br->ses;
  return !z->on ? "ring not armed" : !z->xfer ? "ring armed, card idle" : z->paused ? "ring armed, transfer paused" : "ring armed, card in a transfer";
}

static void sb_exec(isa8888_bridge *br) {
  const uint8_t *a = br->dsp_args;
  uint8_t c = br->dsp_cmd;
  uint32_t len16 = ((uint32_t)a[0] | ((uint32_t)a[1] << 8)) + 1u;
  uint32_t rate = br->sb_tc_rate;

  if (br->dsp_log_n < br->cfg.sb_dsp_log) {
    char args[16] = "";
    unsigned k;
    for (k = 0; k < br->dsp_need && k < 3; ++k)
      snprintf(args + strlen(args), sizeof(args) - strlen(args), " %02X", a[k]);
    br->dsp_log_n++;
    logf_(br, ISA8888_LOG_INFO, "SB DSP %u: %02Xh%s (%s)", br->dsp_log_n, c, args, ses_state(br));
  }

  if (c >= 0xB0 && c <= 0xBF) {
    /* 2026-12-14 (NOT YET RUN ON THE CARD): SB16 16-bit output on the
       session ring.  Length = samples - 1 (both channels counted), two bytes
       each; mode bit 5 stereo.  The PicoGUS takes it over its one 8-bit DMA
       channel (BLASTER H = D). */
    uint32_t n = (((uint32_t)a[1] | ((uint32_t)a[2] << 8)) + 1u) * 2u;
    if (c & 0x08) {
      warn_once(br, WARN_SB_RECORD, "SB recording is not supported yet");
      return;
    }
    if (!ses_mode(br)) {
      warn_once(br, WARN_SB_16BIT, "16-bit SB16 DMA (DSP Bxh) needs the session ring (isa8888 sb ring=true)");
      return;
    }
    rate = (br->sb16_rate ? br->sb16_rate : rate) * 2u * ((a[0] & 0x20) ? 2u : 1u);
    br->sb_w16_next = 1;
    sb_start(br, (c & 0x04) != 0, n, rate, 0);
    br->sb_w16_next = 0;
    return;
  }
  if (c >= 0xC0 && c <= 0xCF) {
    uint32_t n = ((uint32_t)a[1] | ((uint32_t)a[2] << 8)) + 1u;
    if (c & 0x08) {
      warn_once(br, WARN_SB_RECORD, "SB recording is not supported yet");
      return;
    }
    if (br->sb16_rate)
      rate = br->sb16_rate * ((a[0] & 0x20) ? 2u : 1u);
    sb_start(br, (c & 0x04) != 0, n, rate, 0);
    return;
  }
  switch (c) {
  case 0x40:
    if (br->sb_tc_prev && br->sb_tc_prev != (uint16_t)(a[0] + 1u))
      br->stats.sb_rate_changes++;
    br->sb_tc_prev = (uint16_t)(a[0] + 1u);
    br->sb_tc_rate = sb_tc_to_rate(a[0]);
    br->sb16_rate = 0; /* PicoGUS: 40h sets sample_rate = 0 (the time constant drives) */
    if (ses_mode(br)) {
      if (!br->ses.on && br->d16)
        break; /* the start command says which channel (ses_channel) */
      if (!br->ses.on)
        br->ses_arm_due = 1, br->ses_arm_by = 0x40; /* once this byte has landed (sb_write) */
      else
        ses_new_rate(br, br->sb_tc_rate); /* (iv): no re-arm */
    }
    break;
  case 0x41: case 0x42:
    br->sb16_rate = ((uint32_t)a[0] << 8) | a[1];
    if (!br->ses.on && !br->d16 && ses_mode(br) && br->sb16_rate)
      br->ses_arm_due = 1, br->ses_arm_by = c; /* an SB16 program may never send 40h: arm after its rate, as after a first 40h */
    break;
  case 0x48:
    br->sb_block = len16;
    break;
  case 0x14:
    sb_start(br, 0, len16, rate, 0);
    break;
  case 0x74: case 0x75: /* 4-bit ADPCM: two samples per DMA byte */
    sb_start(br, 0, len16, rate / 2, 0);
    break;
  case 0x76: case 0x77: /* 2.6-bit ADPCM */
    sb_start(br, 0, len16, rate / 3, 0);
    break;
  case 0x16: case 0x17: /* 2-bit ADPCM */
    sb_start(br, 0, len16, rate / 4, 0);
    break;
  case 0x91:
    br->dsp_highspeed = 1;
    sb_start(br, 0, br->sb_block, rate, 0);
    break;
  case 0x1C:
    sb_start(br, 1, br->sb_block, rate, 0);
    break;
  case 0x90:
    br->dsp_highspeed = 1;
    sb_start(br, 1, br->sb_block, rate, 0);
    break;
  case 0x7D:
    sb_start(br, 1, br->sb_block, rate / 2, 0);
    break;
  case 0x7F:
    sb_start(br, 1, br->sb_block, rate / 3, 0);
    break;
  case 0x1F:
    sb_start(br, 1, br->sb_block, rate / 4, 0);
    break;
  case 0x80:
    sb_start(br, 0, len16, rate, 1);
    break;
  case 0x24: case 0x2C: case 0x98: case 0x99:
    warn_once(br, WARN_SB_RECORD, "SB recording is not supported yet");
    break;
  case 0xD0: case 0xD5: /* D5h: SB16 16-bit pause (the PicoGUS treats it as D0h) */
    if (br->ses.away_play) {
      br->ses.away_play = 0; /* the card is paused already, and stays so */
      br->dsp_swallow = 1;
    } else if (br->ses.on)
      ses_pause(br);
    else
      sb_pause(br);
    break;
  case 0xD4: case 0xD6: /* D6h: SB16 16-bit continue */
    if (br->ses.away && br->ses.xfer) {
      br->ses.away_play = 1; /* sent when the ring is back */
      br->ses.t_away = br->be.now_us(br->be.ctx);
      br->dsp_swallow = 1;
    } else if (br->ses.on)
      ses_continue(br);
    else
      sb_continue(br);
    break;
  case 0xD9: /* SB16 16-bit exit auto-init (the PicoGUS treats it as DAh) */
  case 0xDA:
    if (br->run.active && br->run.autoinit)
      br->run.exit_auto = 1;
    if (br->ses.xfer && br->ses.autoinit)
      br->ses.exit_auto = 1;
    break;
  case 0xF2:
    irq_raise(br);
    break;
  default:
    break;
  }
}

static void sb_dsp_reset(isa8888_bridge *br) {
  if (br->dsp_log_n < br->cfg.sb_dsp_log) {
    br->dsp_log_n++;
    logf_(br, ISA8888_LOG_INFO, "SB DSP %u: reset (226h 1 then 0; %s)", br->dsp_log_n, ses_state(br));
  }
  /* The guest's reset 1 reached the card while the channel was live: give
     that channel time to serve the card's last request (rule 5). */
  if (br->run.active && br->armed && br->t_reset_hi && !br->ses.on)
    sb_wait_until(br, br->t_reset_hi + SB_DRQ_SETTLE_US);
  if (br->ses.on)
    br->stats.sb_ses_resets++;
  ses_reset(br); /* (vi): the ring stays armed */
  sb_stop(br);
  br->dsp_in_cmd = 0;
  br->dsp_highspeed = 0;
  br->sb_tc_rate = 0;
  br->sb16_rate = 0;
  br->sb_block = 0;
  irq_lower(br);
}

/* Mixer 81h bit 5: the card asks for its 16-bit sound on DMA 5 (CT2230; the
   Plug and Play cards ignore it).  Each write followed by a read. */
static uint8_t mix81(isa8888_bridge *br, int v) {
  raw_write(br, (uint16_t)(br->cfg.base + 4), 0x81);
  (void)raw_read(br, br->cfg.base);
  if (v >= 0) {
    raw_write(br, (uint16_t)(br->cfg.base + 5), (uint8_t)v);
    (void)raw_read(br, br->cfg.base);
  }
  return raw_read(br, (uint16_t)(br->cfg.base + 5));
}

static void d16_off(isa8888_bridge *br, const char *why) {
  br->d16 = 0;
  (void)br->be.dma16_open(br->be.ctx, 0, 0, NULL, 0);
  if (why)
    logf_(br, ISA8888_LOG_WARN, "SB16: %s: a game's 16-bit sound goes over the card's DMA %d", why, br->cfg.dma);
}

/* Before the game's first access: the card is idle and no channel armed. */
static void d16_card_on(isa8888_bridge *br) {
  uint8_t v;
  if (!br->d16 || br->dead || br->ses.on)
    return;
  br->guest_io = 0;
  br->sb_mix81_old = mix81(br, -1);
  v = br->dead ? 0 : mix81(br, (br->sb_mix81_old & 0x1F) | 0x20);
  br->guest_io = 1;
  if (br->dead)
    return;
  br->sb_mix81 = v;
  if ((v & 0xE0) != 0x20) {
    br->guest_io = 0;
    (void)mix81(br, br->sb_mix81_old);
    br->guest_io = 1;
    d16_off(br, "the card did not take DMA 5 in mixer 81h");
    return;
  }
  br->sb_mix81_set = 1;
  logf_(br, ISA8888_LOG_INFO, "SB16: mixer 81h was %02X, now %02X: 16-bit sound on DMA %d", br->sb_mix81_old, v, br->cfg.dma16);
}

/* Letting go: the channel is finished, the card idle. */
static void d16_card_off(isa8888_bridge *br) {
  if (!br->d16)
    return;
  if (br->sb_mix81_set && !br->dead && !br->r6_block && !br->armed) {
    (void)mix81(br, br->sb_mix81_old);
    logf_(br, ISA8888_LOG_INFO, "SB16: mixer 81h back to %02X", br->sb_mix81_old);
  }
  d16_off(br, NULL);
}

static void sb_mixer_init(isa8888_bridge *br) {
  static const uint8_t reg[2] = {0x26, 0x04};
  uint32_t v[2];
  unsigned i;
  br->sb_mixinit_done = 1;
  d16_card_on(br);
  v[0] = br->cfg.sb_mixer_fm; v[1] = br->cfg.sb_mixer_voice;
  if ((!v[0] && !v[1]) || br->dead || br->ses.on)
    return;
  br->guest_io = 0;
  for (i = 0; i < 2 && !br->dead; ++i) {
    if (!v[i]) continue;
    raw_write(br, (uint16_t)(br->cfg.base + 4), reg[i]);
    raw_read(br, br->cfg.base);
    raw_write(br, (uint16_t)(br->cfg.base + 5), (uint8_t)(v[i] - 1u));
    raw_read(br, br->cfg.base);
    logf_(br, ISA8888_LOG_INFO, "SB mixer: %02Xh (%s volume) = %02X at start, card idle", reg[i], i ? "voice" : "FM", (unsigned)(v[i] - 1u));
  }
  br->guest_io = 1;
}

static void sb_write(isa8888_bridge *br, uint16_t port, uint8_t val) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  if (!br->sb_mixinit_done)
    sb_mixer_init(br);
  if (off == SB_WRITE && br->cfg.dma16 >= 0 && !br->dsp_highspeed && !br->dsp_in_cmd && !br->dsp_reset_high && !br->dead && ses_mode(br))
    ses_channel(br, val);
  if (off == 5 && br->sb_mix_idx == 0x81)
    br->sb_mix81 = val; /* the game picks the card's 16-bit channel itself */
  if (sb_is_opl(port)) {
    unsigned bank = (port >> 1) & 1u, reg;
    br->stats.sb_opl_writes++;
    if (!(port & 1u))
      br->opl_gidx[bank] = val;
    if (port == 0x388u)
      br->opl_idx = val;
    else if (port == 0x389u && br->opl_idx == 4) { /* timer control, as opl_pico.c */
      if (val & 0x80)
        br->opl_timers = 0;
      else {
        if (!(val & 0x40)) br->opl_timers = (uint8_t)((br->opl_timers & ~1u) | (val & 1u));
        if (!(val & 0x20)) br->opl_timers = (uint8_t)((br->opl_timers & ~2u) | (val & 2u));
      }
    }
    if (ses_live(br))
      br->stats.sb_opl_writes_dma++;
    if (port & 1u) { /* data: the "AdLib detail" counts (both modes) */
      unsigned dr = br->opl_gidx[bank];
      if (bank) br->stats.sb_opl_bank2++;
      if (bank && dr == 0x05) br->stats.sb_opl_reg105 = (uint32_t)val + 1u;
      if (!bank && dr >= 0xB0 && dr <= 0xB8 && (val & 0x20)) {
        static const uint8_t car[9] = {3, 4, 5, 11, 12, 13, 19, 20, 21};
        unsigned tr = 0x40u + car[dr - 0xB0], tl = (br->opl_shk[0][tr >> 3] & (1u << (tr & 7))) ? (br->opl_sh[0][tr] & 0x3Fu) : 0u;
        br->stats.sb_opl_keyons++;
        br->stats.sb_opl_keyon_tl_sum += tl;
        if (tl == 0x3F) br->stats.sb_opl_keyons_silent++;
      }
    }
    if (br->cfg.sb_opl_all_writes) {
      br->stats.sb_opl_card_writes++;
      raw_write(br, port, val);
      if (port & 1u) { /* keep the shadow (exit key-off, detail counts) */
        unsigned dr = br->opl_gidx[bank];
        br->opl_sh[bank][dr] = val;
        br->opl_shk[bank][dr >> 3] |= (uint8_t)(1u << (dr & 7));
        br->opl_csel[bank] = -1;
      }
      return;
    }
    if (!(port & 1u)) { /* select: sent with the next data write */
      br->stats.sb_opl_sel_skipped++;
      return;
    }
    reg = br->opl_gidx[bank];
    if (br->opl_log_n < br->cfg.sb_opl_log) {
      int same = !(bank == 0 && reg >= 1 && reg <= 4) && (br->opl_shk[bank][reg >> 3] & (1u << (reg & 7))) && br->opl_sh[bank][reg] == val;
      br->opl_log_n++;
      logf_(br, ISA8888_LOG_INFO, "SB OPL %u: %s%02X = %02X%s", br->opl_log_n, bank ? "bank 2 " : "", reg, val,
            same ? " (unchanged: not sent)" : "");
    }
    if (!(bank == 0 && reg >= 1 && reg <= 4) && (br->opl_shk[bank][reg >> 3] & (1u << (reg & 7))) &&
        br->opl_sh[bank][reg] == val) {
      br->stats.sb_opl_data_skipped++;
      return;
    }
    if (br->opl_csel[bank] != (int16_t)reg || br->cfg.sb_opl_read_after_write) {
      /* the deferred select is sent after all; with read after write always
         (select, read, data, read: the pattern sb-step-test opl=2000
         oplread=2 ran 600 000 times during DMA) */
      if (br->stats.sb_opl_sel_skipped)
        br->stats.sb_opl_sel_skipped--;
      br->stats.sb_opl_card_writes++;
      raw_write(br, (uint16_t)(port - 1u), (uint8_t)reg);
      br->opl_csel[bank] = (int16_t)reg;
    }
    br->stats.sb_opl_card_writes++;
    raw_write(br, port, val);
    br->opl_sh[bank][reg] = val;
    br->opl_shk[bank][reg >> 3] |= (uint8_t)(1u << (reg & 7));
    return;
  }
  br->sb_just_started = 0;
  if (off == SB_WRITE && br->ses.hold_n) {
    if (br->ses.hold_n < sizeof(br->ses.hold))
      br->ses.hold[br->ses.hold_n++] = val;
    ses_try_back(br);
    return;
  }
  if (off == 4)
    br->sb_mix_idx = val;
  if (off == 5 && br->sb_mix_idx == 0x0E)
    br->sb_mix0e = val;
  else if (off == 5 && br->sb_mix_idx == 0x00)
    br->sb_mix0e = 0; /* mixer reset */
  /* the game's mixer data access goes to the game's index */
  if (off == 5 && br->sb_mix_idx >= 0 && br->sb_card_mix_idx != br->sb_mix_idx)
    raw_write(br, (uint16_t)(br->cfg.base + 4), (uint8_t)br->sb_mix_idx);
  /* 2026-12-13 (ST3 silent on the card, Second Reality not): the game's own
     mixer writes, which the simulated card does not apply to its WAV */
  if (off == 5 && br->sb_mix_logged < br->cfg.sb_dsp_log) {
    br->sb_mix_logged++;
    logf_(br, ISA8888_LOG_INFO, "SB mixer write by the game: %02Xh = %02X (%s)", (unsigned)(br->sb_mix_idx & 0xFF), (unsigned)val,
          br->sb_mix_idx == 0x00 ? "mixer reset" : br->sb_mix_idx == 0x04 ? "voice volume" : br->sb_mix_idx == 0x22 ? "master volume" :
          br->sb_mix_idx == 0x26 ? "FM volume" : br->sb_mix_idx == 0x0E ? "output: stereo/filter" : br->sb_mix_idx == 0x0A ? "mic" :
          br->sb_mix_idx == 0x0C ? "input" : br->sb_mix_idx == 0x28 ? "CD volume" : br->sb_mix_idx == 0x2E ? "line volume" : "other");
  }
  /* before a DSP byte that may start a transfer, while the card is not
     asking: the card's mixer index to 82h for read-only polling */
  if (off == SB_WRITE && br->ses.on)
    ses_mix_prime(br);
  if (off == SB_RESET) {
    if (val & 1) {
      br->dsp_reset_high = 1;
    } else if (br->dsp_reset_high) {
      br->dsp_reset_high = 0;
      sb_dsp_reset(br);
    }
  } else if (off == SB_WRITE && !br->dsp_highspeed) {
    if (!br->dsp_in_cmd) {
      br->dsp_cmd = val;
      br->stats.sb_dsp_cmd_n[val]++;
      br->sb_reply_wait = (uint8_t)dsp_replies(val);
      br->dsp_need = dsp_arg_count(val);
      br->dsp_have = 0;
      memset(br->dsp_args, 0, sizeof(br->dsp_args));
      if (br->dsp_need)
        br->dsp_in_cmd = 1;
      else
        sb_exec(br);
    } else {
      br->dsp_args[br->dsp_have++] = val;
      if (br->dsp_have >= br->dsp_need) {
        br->dsp_in_cmd = 0;
        sb_exec(br);
      }
    }
  }
  if (off == SB_WRITE && br->dsp_swallow) {
    br->dsp_swallow = 0;
    return;
  }
  if (br->sb_just_started && br->ses.away && br->ses.xfer) {
    /* the start waits for the ring: the card would ask in vain */
    br->sb_just_started = 0;
    br->ses.hold[0] = val;
    br->ses.hold_n = 1;
    br->stats.sb_ring_held++;
    ses_try_back(br);
    return;
  }
  raw_write(br, port, val);
  if (off == 5)
    sb_mix_restore(br); /* sb mixer restore: index 82h back after the game's mixer write */
  if (off == SB_RESET && (val & 1))
    br->t_reset_hi = br->be.now_us(br->be.ctx);
  /* The card starts clocking when the last command byte lands. */
  if (br->sb_just_started && br->run.active)
    br->run.t0 = br->be.now_us(br->be.ctx);
  if (br->sb_just_started && br->ses.xfer)
    ses_start_clock(br);
  br->sb_just_started = 0;
  /* Session ring: arm right after the guest's 40h xx has reached the card
     (the proven point: stage 7 armed right after A6h). */
  if (br->ses_arm_due) {
    br->ses_arm_due = 0;
    if (!br->ses.on && !br->dead)
      (void)ses_arm(br, 0, val);
  }
}

/* AdLib/OPL at guest 388h-38Bh (2026-12-13).  The PicoGUS SB build decodes
   OPL at its SB base +0..3 (and +8/9) as well as at 388h, so "ports=...,
   388-38b:8220" sends the game's OPL to real 8220-8223, inside the proven SB
   window: no new IT8888 window.  On the card, base+0 read = OPL status and
   base+2 read = bank-2 status, but base+1/+3 reads go to the DSP (sbdsp_read),
   so the game's reads of 389h/38Bh are answered here (FFh) and never sent. */

static uint8_t sb_read(isa8888_bridge *br, uint16_t port) {
  uint16_t off = (uint16_t)(port - br->cfg.base);
  uint16_t ackoff;
  uint8_t v;
  if (!br->sb_mixinit_done)
    sb_mixer_init(br);
  if (sb_is_opl(port)) {
    if (port & 1u) {
      br->stats.sb_opl_reads_local++;
      return 0xFF;
    }
    if (port == 0x388u && !br->opl_timers && !br->cfg.sb_opl_card_status && br->opl_idle_known) {
      br->stats.sb_opl_status_local++;
      return br->opl_idle_st;
    }
    br->stats.sb_opl_reads++;
    {
      uint8_t v = raw_read(br, port);
      /* the first status read goes to the card: its low bits (06h OPL2,
         00h OPL3; the owner's picogus-sb-dbopl3 answered 00h on 2026-12-13)
         are what the bridge answers from then on while no timer runs */
      if (port == 0x388u && !br->stats.sb_opl_status_first && !br->dead)
        br->stats.sb_opl_status_first = (uint32_t)v + 1u;
      if (port == 0x388u && !br->opl_idle_known && !br->dead) {
        br->opl_idle_st = (uint8_t)(v & 0x1Fu);
        br->opl_idle_known = 1;
      }
      return v;
    }
  }
  if (off == 5 && br->sb_mix_idx >= 0 && br->sb_card_mix_idx != br->sb_mix_idx)
    raw_write(br, (uint16_t)(br->cfg.base + 4), (uint8_t)br->sb_mix_idx);
  ackoff = br->ses.w16 ? SB_RSTAT16 : SB_RSTAT; /* 2xFh acknowledges a 16-bit transfer's IRQ */
  if (off == ackoff && br->cfg.sb_self_ack && br->ses.on && br->ses.xfer && !br->dead &&
      !br->sb_reply_wait) {
    /* the bridge has acknowledged the card already; a read here could
       acknowledge the card's next block IRQ before the bridge saw it */
    br->stats.sb_guest_acks_local++;
    irq_lower(br);
    br->ses.guest_acked = 1;
    return ackoff == SB_RSTAT16 ? 0xFF : 0x7F;
  }
  if (off == SB_WRITE && br->ses.hold_n)
    return 0xFF; /* busy: the start command waits for the ring */
  v = raw_read(br, port);
  /* 2026-12-26 (Doom on the CT2230 next to a GUS): on an SB16 the game's
     handler asks mixer 82h whether the IRQ is the card's.  When the bridge
     raises block ends late, or from the clock, the game's last acknowledge may
     have cleared the card's bit already: the game would take the IRQ for
     another device's and never catch up.  Until it acknowledges, the bit is
     set, as on a card whose IRQ line is up. */
  if (off == 5 && br->sb_card_mix_idx == 0x82 && br->ses.on && br->ses.xfer && !br->ses.guest_acked &&
      !br->dead && !(v & ses_ibit(br))) {
    v |= ses_ibit(br);
    br->stats.sb_irq_shown++;
  }
  if (off == 5)
    sb_mix_restore(br); /* sb mixer restore: index 82h back after the game's mixer read */
  if (off == SB_RDATA)
    br->sb_reply_wait = 0;
  if (off == ackoff) {
    irq_lower(br); /* reading 2xEh acknowledges the 8-bit IRQ (2xFh the 16-bit one) */
    br->ses.guest_acked = 1;
    br->ses.t_unlooked = br->ses.on && br->ses.xfer && br->cfg.sb_hold ? br->be.now_us(br->be.ctx) : 0;
    /* the guest's ISR refills now or just after: copy what it has so far */
    if (br->ses.on && br->ses.xfer && !br->dead) {
      uint64_t now = br->be.now_us(br->be.ctx);
      br->ses.t_feed = now;
      ses_feed(br, ses_card_bytes(br, now));
    }
  }
  return v;
}

/* ----------------------------------------------------------------- public */

void isa8888_config_defaults(isa8888_config *cfg, int card) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->card = card;
  cfg->irq = -1;
  cfg->midi_irq = -1;
  cfg->dma = -1;
  cfg->dma16 = -1;
  if (card == ISA8888_CARD_GUS) {
    cfg->base = 0x240;
    cfg->irq = 5;
    cfg->dma = 1;
    cfg->gus_pio_word = 1; /* proven 2026-12-11: 96% speed, clean sound */
    cfg->gus_pio_dword = 1; /* io-timing 2026-12-11: 32-bit upload write verified */
  } else if (card == ISA8888_CARD_NE2K) {
    cfg->base = 0x300;
    cfg->irq = 3;
    cfg->dma = -1;             /* PIO only: an NE2000 has no ISA DMA */
    cfg->status_poll_ticks = 1; /* ISR every emulated ms */
    cfg->slow_stop_us = 20000;
  } else if (card == ISA8888_CARD_SB) {
    cfg->base = 0x220;
    cfg->irq = 5;
    cfg->dma = 1;
    cfg->slow_stop_us = 20000; /* sb-step-test's 20 ms stop */
    cfg->sb_opl_read_after_write = 1; /* 2026-12-13: the pattern tested clean during DMA */
    cfg->sb_read_after_write_dma = 1;
  }
}

int isa8888_config_add_range(isa8888_config *cfg, uint16_t first, uint16_t last,
                             uint16_t host_first) {
  isa8888_port_range *r;
  if (cfg->n_ranges >= ISA8888_MAX_RANGES || last < first)
    return -1;
  r = &cfg->ranges[cfg->n_ranges++];
  r->guest_first = first;
  r->guest_last = last;
  r->host_first = host_first;
  return 0;
}

int isa8888_config_parse_ports(isa8888_config *cfg, const char *spec,
                               uint16_t alias) {
  const char *p = spec;
  while (p && *p) {
    char *end;
    unsigned long first, last, host;
    while (*p == ' ' || *p == ',' || *p == ';')
      p++;
    if (!*p)
      break;
    first = strtoul(p, &end, 16);
    if (end == p)
      return -1;
    last = first;
    p = end;
    if (*p == '-') {
      p++;
      last = strtoul(p, &end, 16);
      if (end == p)
        return -1;
      p = end;
    }
    host = first + alias;
    if (*p == ':') { /* explicit real port for the first guest port */
      p++;
      host = strtoul(p, &end, 16);
      if (end == p)
        return -1;
      p = end;
    }
    if (*p && *p != ' ' && *p != ',' && *p != ';')
      return -1;
    if (first > 0xFFFF || last > 0xFFFF || last < first ||
        host + (last - first) > 0xFFFF)
      return -1;
    if (isa8888_config_add_range(cfg, (uint16_t)first, (uint16_t)last,
                                 (uint16_t)host) != 0)
      return -1;
  }
  return 0;
}

isa8888_bridge *isa8888_create(const isa8888_config *cfg,
                               const isa8888_backend *be,
                               const isa8888_host *host) {
  isa8888_bridge *br;
  if (!cfg || !be || !host || !be->port_read || !be->port_write ||
      !be->now_us || !be->sleep_ms)
    return NULL;
  br = (isa8888_bridge *)calloc(1, sizeof(*br));
  if (br) {
    br->sb_mix_idx = -1;
    br->sb_card_mix_idx = -1;
    br->opl_csel[0] = br->opl_csel[1] = -1;
  }
  if (!br)
    return NULL;
  br->cfg = *cfg;
  br->be = *be;
  br->host = *host;
  br->gus_mixctl = 0x0B; /* GF1 power-on: line out on, IRQ latches enabled */

  /* The driver's init puts the IT8888's own DDMA slave registers at real
     ports 8380-83FF (cfg40-4C, channel 0 at 8380).  A passthrough range that
     lands there would turn guest writes (OPL at 388h + 8000h, for example)
     into DDMA register writes, so refuse to start rather than risk it. */
  {
    int i;
    for (i = 0; i < br->cfg.n_ranges; i++) {
      const isa8888_port_range *r = &br->cfg.ranges[i];
      uint32_t lo = r->host_first;
      uint32_t hi = lo + (uint32_t)(r->guest_last - r->guest_first);
      uint32_t p, hit = 0;
      /* the DDMA registers are alias + 380h-3FFh, whatever the alias */
      for (p = lo; p <= hi && p <= 0xFFFFu; p++)
        if (ISA8888_IS_DDMA_REG(p)) { hit = p; break; }
      if (hit) {
        logf_(br, ISA8888_LOG_ERROR,
              "ports %03X-%03X map to real %04X-%04X, inside the IT8888 DDMA "
              "registers %04X-%04X. Use e.g. %03X-%03X:%04X. Bridge not "
              "started.",
              r->guest_first, r->guest_last, (unsigned)lo, (unsigned)hi,
              (unsigned)((hit & 0xF000u) + 0x380u), (unsigned)((hit & 0xF000u) + 0x3FFu),
              r->guest_first, r->guest_last, (unsigned)((hit & 0xF000u) + 0x400u + (r->guest_first & 0x3FFu)));
        free(br);
        return NULL;
      }
    }
  }

  if (!br->cfg.ddma_rate) br->cfg.ddma_rate = 120000;
  if (!br->cfg.dma_settle_ms) br->cfg.dma_settle_ms = 1;
  if (!br->cfg.dma_poll_ms) br->cfg.dma_poll_ms = 1;
  if (!br->cfg.dma_min_gap_ms) br->cfg.dma_min_gap_ms = 2;
  if (!br->cfg.status_poll_ticks) br->cfg.status_poll_ticks = 2;
  if (!br->cfg.dma_timeout_ms) br->cfg.dma_timeout_ms = 3000;
  if (!br->cfg.sb_run_max) br->cfg.sb_run_max = 32768;
  if (!br->cfg.sb_slack) br->cfg.sb_slack = 2048;
  if (!br->cfg.sb_single_guard_us) br->cfg.sb_single_guard_us = 3000;

  if (br->cfg.card == ISA8888_CARD_GENERIC)
    br->cfg.dma = -1;
  if (br->cfg.card == ISA8888_CARD_GUS && br->cfg.gus_upload_ddma && br->cfg.dma >= 0 &&
      !be->ddma_arm_start) {
    logf_(br, ISA8888_LOG_WARN,
          "gus upload = ddma refused: this it8888vdma does not report DDMA "
          "config settle (GET_FEATURES bit 2). Using PIO uploads.");
    br->cfg.gus_upload_ddma = 0;
  }
  if (br->cfg.dma16 == 0)
    br->cfg.dma16 = -1;
  if (br->cfg.dma16 >= 0 && (br->cfg.dma16 != 5 || br->cfg.card != ISA8888_CARD_SB || !br->cfg.sb_ring || br->cfg.dma < 0)) {
    logf_(br, ISA8888_LOG_WARN, "dma16 = %d not used: it must be 5, for a Sound Blaster 16 with the session ring (sb ring) and dma set",
          br->cfg.dma16);
    br->cfg.dma16 = -1;
  }
  if (br->cfg.dma >= 0) {
    /* Rule 3: never unmask a channel nothing drives (the channel-0 freeze). */
    if (br->cfg.dma != 1 && br->cfg.dma != 3) {
      logf_(br, ISA8888_LOG_ERROR,
            "DMA channel %d refused: only 8-bit channels 1 and 3 are "
            "supported. DMA disabled.", br->cfg.dma);
      br->cfg.dma = -1;
    } else if (br->cfg.card == ISA8888_CARD_GUS && !br->cfg.gus_upload_ddma) {
      /* PIO uploads: no host DMA buffer, no DDMA, nothing allocated in the
         driver.  Only the emulated 8237 and guest memory are needed. */
      if (!host->dma_get || !host->dma_set || !host->mem_read)
        br->cfg.dma = -1;
      else {
        br->buf_size = ISA8888_DMA_MAX;
        br->dram_shadow = (uint8_t *)malloc(0x100000u);
        br->dram_valid = (uint8_t *)calloc(1, 0x100000u / 8u);
        if (br->be.port_batch && !br->cfg.gus_batch_off)
          br->bq = (isa8888_port_op *)malloc(ISA8888_BATCH_MAX * sizeof(isa8888_port_op));
        logf_(br, ISA8888_LOG_INFO, "GUS uploads: %s",
              br->bq ? "batched port writes (it8888vdma PORT_BATCH)"
                     : br->cfg.gus_batch_off ? "one driver call per port write (gus batch = off)"
                     : "one driver call per port write (this it8888vdma has no PORT_BATCH)");
        logf_(br, ISA8888_LOG_INFO, "GUS uploads: %s",
              br->cfg.gus_pio_dword && br->be.port_write32
                  ? "one 32-bit write per changed byte (gus pio dword)"
                  : br->cfg.gus_pio_word && br->be.port_write16
                        ? "16-bit address write + data write per changed byte"
                        : "address and data byte writes per changed byte");
        if (!br->dram_shadow || !br->dram_valid) {
          isa8888_destroy(br);
          return NULL;
        }
      }
    } else if (!be->dma_buf_size || !be->dma_write || !be->ddma_arm_start ||
               !be->ddma_finish || !host->dma_get || !host->dma_set ||
               !host->mem_read) {
      br->cfg.dma = -1;
    } else {
      br->buf_size = be->dma_buf_size(be->ctx);
      if (br->buf_size > ISA8888_DMA_MAX)
        br->buf_size = ISA8888_DMA_MAX;
      if (br->cfg.card == ISA8888_CARD_GUS) {
        /* For the fall-back to PIO uploads after a failed DDMA upload. */
        br->dram_shadow = (uint8_t *)malloc(0x100000u);
        br->dram_valid = (uint8_t *)calloc(1, 0x100000u / 8u);
        if (!br->dram_shadow || !br->dram_valid) {
          isa8888_destroy(br);
          return NULL;
        }
      }
      if (br->buf_size < 4096) {
        logf_(br, ISA8888_LOG_ERROR,
              "no usable host DMA buffer below 16 MB. DMA disabled.");
        br->cfg.dma = -1;
      }
    }
  }
  if (br->cfg.card == ISA8888_CARD_GUS) {
    br->gv = (uint8_t *)malloc(0x100000u);
    br->gv_valid = (uint8_t *)calloc(1, 0x100000u / 8u);
    br->gv_dma = (uint8_t *)calloc(1, 0x100000u / 8u);
    if (!br->gv || !br->gv_valid || !br->gv_dma) {
      isa8888_destroy(br);
      return NULL;
    }
  }
  if (br->cfg.dma < 0)
    br->cfg.dma16 = -1;
  if (br->cfg.dma16 >= 0) {
    char err[200] = "this backend, or a second card on the ISA8888, leaves only the 8-bit channel";
    uint32_t n = br->cfg.sb_ring_len ? br->cfg.sb_ring_len : SES_RING_DEFAULT;
    if (n > br->buf_size)
      n = br->buf_size;
    if (n < 4096u)
      n = 4096u;
    if (br->be.dma16_open && br->be.dma16_open(br->be.ctx, (unsigned)br->cfg.dma16, n, err, sizeof(err)) == 0)
      br->d16 = 1; /* the card's mixer at the first access */
    else
      logf_(br, ISA8888_LOG_WARN, "SB16: the card's DMA %d is not used (%s): a game's 16-bit sound goes over the card's DMA %d",
            br->cfg.dma16, err, br->cfg.dma);
  }
  if (br->cfg.dma >= 0) {
    br->shadow = (uint8_t *)calloc(1, br->buf_size);
    br->scratch = (uint8_t *)calloc(1, br->buf_size);
    if (br->cfg.sb_tap)
      br->tap = (uint8_t *)calloc(1, 0x10000u);
    if (!br->shadow || !br->scratch || (br->cfg.sb_tap && !br->tap)) {
      isa8888_destroy(br);
      return NULL;
    }
    if (br->cfg.sb_run_max + br->cfg.sb_slack > br->buf_size)
      br->cfg.sb_run_max = br->buf_size - br->cfg.sb_slack;
    br->dma_ok = 1;
  }

  if (br->cfg.card == ISA8888_CARD_GUS &&
      (!map_port(br, (uint16_t)(br->cfg.base + GUS_IRQSTAT), NULL) ||
       !map_port(br, (uint16_t)(br->cfg.base + GUS_DATAHI), NULL)))
    warn_once(br, WARN_UNMAPPED,
              "GUS profile: base+006h and base+105h must both be in the "
              "passthrough port list");
  if (br->cfg.card == ISA8888_CARD_SB &&
      !map_port(br, (uint16_t)(br->cfg.base + SB_WRITE), NULL))
    warn_once(br, WARN_UNMAPPED,
              "SB profile: base+0Ch must be in the passthrough port list");
  if (br->cfg.card == ISA8888_CARD_NE2K)
    ne_detect(br);
  return br;
}

/* Leave the card quiet when the emulator lets go of it (exit, reset): a
   running GF1 keeps looping whatever voice was active.  Same writes as
   it8888ctl gus-voice-stop (voice select base+102h, reg 00h = 03h stop,
   reg 0Dh = 03h volume ramp stop) for all 32 voices, then the master reset
   (reg 4Ch = 00h) that gus_enable_dac_sequence starts with; the card stays
   in reset, DAC off, until the next program initialises it.  Only ports in
   base+102h..105h (real 8342-8345). */
static void gus_silence(isa8888_bridge *br) {
  uint16_t base = br->cfg.base;
  uint16_t sel = (uint16_t)(base + GUS_REGSEL), hi = (uint16_t)(base + GUS_DATAHI);
  unsigned v;
  if (br->dead || !map_port(br, (uint16_t)(base + 0x102), NULL) || !map_port(br, hi, NULL))
    return;
  logf_(br, ISA8888_LOG_DEBUG, "GUS: stopping all voices and putting the GF1 in reset");
  for (v = 0; v < 32; ++v) {
    raw_write(br, (uint16_t)(base + 0x102), (uint8_t)v);
    raw_write(br, sel, 0x00);
    raw_write(br, hi, 0x03);
    raw_write(br, sel, 0x0D);
    raw_write(br, hi, 0x03);
  }
  raw_write(br, sel, GUS_REG_RESET);
  raw_write(br, hi, 0x00);
  br->be.sleep_ms(br->be.ctx, 1);
  if (br->dram_valid)
    memset(br->dram_valid, 0, 0x100000u / 8u);
}
/* SB, AdLib on the card (2026-12-13): the game is killed with DOSBox-X, so
   its music driver never keys its notes off and the card held one note
   forever.  At exit (after the ring has stopped: no DMA) key off every
   channel the game keyed on, in the read-after-write pattern. */
static void sb_opl_silence(isa8888_bridge *br) {
  unsigned bank, c, n = 0;
  if (br->dead || br->cfg.card != ISA8888_CARD_SB || !br->stats.sb_opl_card_writes)
    return;
  br->guest_io = 0;
  for (bank = 0; bank < 2 && !br->dead; ++bank)
    for (c = 0; c < 9 && !br->dead; ++c) {
      unsigned r = 0xB0u + c;
      uint16_t ap = (uint16_t)(bank ? 0x38Au : 0x388u);
      if (!(br->opl_shk[bank][r >> 3] & (1u << (r & 7))) || !(br->opl_sh[bank][r] & 0x20u))
        continue;
      raw_write(br, ap, (uint8_t)r);
      if (!br->cfg.sb_opl_read_after_write) raw_read(br, br->cfg.base); /* else raw_write reads */
      raw_write(br, (uint16_t)(ap + 1u), (uint8_t)(br->opl_sh[bank][r] & ~0x20u));
      if (!br->cfg.sb_opl_read_after_write) raw_read(br, br->cfg.base); /* else raw_write reads */
      br->opl_sh[bank][r] &= (uint8_t)~0x20u;
      n++;
    }
  /* rhythm mode: BDh bits 4-0 are the five drum keys */
  if (!br->dead && (br->opl_shk[0][0xBD >> 3] & (1u << (0xBD & 7))) && (br->opl_sh[0][0xBD] & 0x1Fu)) {
    raw_write(br, 0x388u, 0xBD);
    if (!br->cfg.sb_opl_read_after_write) raw_read(br, br->cfg.base);
    raw_write(br, 0x389u, (uint8_t)(br->opl_sh[0][0xBD] & 0xE0u));
    if (!br->cfg.sb_opl_read_after_write) raw_read(br, br->cfg.base);
    br->opl_sh[0][0xBD] &= 0xE0u;
    n++;
  }
  if (n)
    logf_(br, ISA8888_LOG_INFO, "SB OPL exit: key off on %u channel(s) (or the rhythm keys) the game left playing; the last card access is a read", n);
}

void isa8888_destroy(isa8888_bridge *br) {
  if (!br)
    return;
  isa8888_quiesce(br);
  gus_skip_flush(br);
  snd_silence(br);
  if (br->cfg.card == ISA8888_CARD_GUS) {
    gus_silence(br);
    /* gus_rule6_read: the GF1 reset is a card write; end on a read so the
       next process's first config cycle does not follow it. */
    if (!br->dead && br->cfg.gus_rule6_read)
      r6_guard(br, "letting go of the card (after the GF1 reset)");
  }
  if (br->cfg.card == ISA8888_CARD_SB)
    sb_opl_silence(br);
  if (br->cfg.card == ISA8888_CARD_NE2K && !br->dead) {
    /* leave the NIC stopped (no more receive into its ring), last access a read */
    raw_write(br, (uint16_t)(br->cfg.base + NE_CR), 0x21);
    (void)raw_read(br, (uint16_t)(br->cfg.base + NE_ISR));
  }
  free(br->shadow);
  free(br->scratch);
  free(br->tap);
  free(br->bq);
  free(br->dram_shadow);
  free(br->dram_valid);
  free(br->gv);
  free(br->gv_valid);
  free(br->gv_dma);
  free(br);
}

int isa8888_ne_8bit(const isa8888_bridge *br) { return br->ne8; }

int isa8888_owns_port(const isa8888_bridge *br, uint16_t port) {
  return map_port(br, port, NULL);
}

uint8_t isa8888_io_read(isa8888_bridge *br, uint16_t port) {
  uint8_t v;
  if (joy_is(br, port)) {
    br->guest_io = 1;
    v = joy_read(br);
    br->guest_io = 0;
    return v;
  }
  gus_async_busy(br, 1);
  if (br->df_on && gus_needs_upload(br, port, 0, 0))
    gus_uploads_done(br);
  if (br->dead)
    return 0xFF;
  br->guest_io = 1;
  if (br->cfg.card == ISA8888_CARD_GUS)
    v = gus_read(br, port);
  else if (br->cfg.card == ISA8888_CARD_SB)
    v = sb_read(br, port);
  else if (br->cfg.card == ISA8888_CARD_NE2K)
    v = ne_read(br, port);
  else
    v = raw_read(br, port);
  br->guest_io = 0;
  midi_after(br, port, 0, v);
  return v;
}

/* ------------------------------------------------------------- joystick */

#define JOY_PORT 0x201u
#define JOY_NEVER 0xFFFFFFFFu
#define JOY_WAIT_US 1600u  /* the longest a stick takes is about 1.1 ms */
#define JOY_FRESH_US 6000u /* a measurement this young is good for the next one too */
#define JOY_GAP_US 60u     /* Windows paused the bridge between two reads for longer: that axis is not known */

static int joy_is(const isa8888_bridge *br, uint16_t port) {
  return port == JOY_PORT && br->host.guest_us && !br->dead && map_port(br, JOY_PORT, NULL);
}

static void joy_measure(isa8888_bridge *br) {
  uint64_t t0, t = 0, last;
  uint32_t us[4] = {JOY_NEVER, JOY_NEVER, JOY_NEVER, JOY_NEVER};
  unsigned i;
  uint8_t v = 0x0F, was = 0x0F;
  raw_write(br, JOY_PORT, 0);
  t0 = last = br->be.now_us(br->be.ctx);
  do {
    v = raw_read(br, JOY_PORT);
    t = br->be.now_us(br->be.ctx);
    for (i = 0; i < 4; ++i)
      if ((was & ~v) & (1u << i)) {
        us[i] = (uint32_t)((t + last) / 2u - t0);
        if (t - last > JOY_GAP_US && br->joy_known && br->joy_axis[i] != JOY_NEVER)
          us[i] = br->joy_axis[i];
      }
    was &= v;
    last = t;
  } while (was && !br->dead && t - t0 < JOY_WAIT_US);
  if (br->dead)
    return;
  memcpy(br->joy_axis, us, sizeof(us));
  br->joy_btn = (uint8_t)(v & 0xF0u);
  br->joy_t = br->joy_btn_t = t;
  br->joy_known = 1;
  br->stats.joy_samples++;
  br->stats.joy_us += t - t0;
  if (t - t0 > br->stats.joy_max_us)
    br->stats.joy_max_us = (uint32_t)(t - t0);
}

static void joy_write(isa8888_bridge *br) {
  uint64_t age = br->be.now_us(br->be.ctx) - br->joy_t;
  int none = br->joy_axis[0] == JOY_NEVER && br->joy_axis[1] == JOY_NEVER && br->joy_axis[2] == JOY_NEVER && br->joy_axis[3] == JOY_NEVER;
  /* no gamepad: each look takes the whole wait, so look twice a second.  An
     upload that runs has the card for itself. */
  if (br->joy_known && (age < (none ? 500000u : JOY_FRESH_US) || gus_async_busy(br, 0)))
    br->stats.joy_reused++;
  else {
    gus_async_busy(br, 1);
    joy_measure(br);
  }
  br->joy_g0 = br->host.guest_us(br->host.ctx);
  br->joy_fired = 1;
}

static uint8_t joy_read(isa8888_bridge *br) {
  uint8_t v = 0;
  unsigned i;
  if (br->joy_fired) {
    uint64_t e = br->host.guest_us(br->host.ctx) - br->joy_g0;
    for (i = 0; i < 4; ++i)
      if (br->joy_axis[i] == JOY_NEVER || e < br->joy_axis[i])
        v |= (uint8_t)(1u << i);
  }
  /* the buttons of the last look serve a game that counts; else ask the card */
  if ((!br->joy_known || br->be.now_us(br->be.ctx) - br->joy_btn_t > 2000u) && !gus_async_busy(br, 0)) {
    br->joy_btn = (uint8_t)(raw_read(br, JOY_PORT) & 0xF0u);
    br->joy_btn_t = br->be.now_us(br->be.ctx);
    if (br->dead)
      return 0xFF;
  }
  return (uint8_t)(v | br->joy_btn);
}

/* ------------------------- sound left playing on a card without a profile */

/* A generic card is ports only, and a MIDI port can sit next to a GUS: a
   program that is closed in the middle of a tune would leave its last notes
   on.  Keep what is needed to end them. */
static void snd_note(isa8888_bridge *br, uint16_t port, uint8_t val) {
  if (port == 0x330 && val < 0xF8)
    br->snd_midi = 1;
  if (br->cfg.card != ISA8888_CARD_GENERIC)
    return;
  if ((port >= 0xC0 && port <= 0xC7) || (port >= 0x1E0 && port <= 0x1E7) || (port >= 0x2C0 && port <= 0x2C7))
    br->snd_psg = port;
  else if (port >= 0x210 && port <= 0x26F && (port & 15u) < 4u)
    br->snd_cms = (uint16_t)(port & 0x3F0u);
  else if (port == 0x388 || port == 0x38A)
    br->snd_opl_reg[port == 0x38A] = val;
  else if (port == 0x389 || port == 0x38B) {
    unsigned b = port == 0x38B, r = br->snd_opl_reg[b];
    br->snd_opl_used = 1;
    if (r >= 0xB0 && r <= 0xB8)
      br->snd_opl_key[b][r - 0xB0] = val;
    else if (r == 0xBD)
      br->snd_opl_key[b][9] = val;
  }
}

static void midi_out(isa8888_bridge *br, uint8_t v) {
  uint64_t t0 = br->be.now_us(br->be.ctx);
  while (raw_read(br, 0x331) & 0x40)
    if (br->dead || br->be.now_us(br->be.ctx) - t0 > 20000u) {
      br->snd_midi = 0; /* it takes no more */
      return;
    }
  raw_write(br, 0x330, v);
}

/* reset, then UART mode; what the port answers is thrown away */
static void midi_to_uart(isa8888_bridge *br) {
  static const uint8_t cmd[2] = {0xFF, 0x3F};
  unsigned i, k;
  for (i = 0; i < 2; ++i) {
    uint64_t t0 = br->be.now_us(br->be.ctx);
    raw_write(br, 0x331, cmd[i]);
    while (raw_read(br, 0x331) & 0x40) /* a reset takes 14 ms */
      if (br->dead || br->be.now_us(br->be.ctx) - t0 > 50000u) {
        br->snd_midi = 0;
        return;
      }
    for (k = 0; k < 64 && !br->dead && !(raw_read(br, 0x331) & 0x80); ++k)
      (void)raw_read(br, 0x330);
  }
}

static void snd_silence(isa8888_bridge *br) {
  unsigned i, b, w, n = 0;
  if (br->dead)
    return;
  br->guest_io = 0;
  if (br->snd_midi && map_port(br, 0x331, NULL)) {
    int smart = !br->midi_uart;
    n |= 1;
    if (smart) /* the intelligent mode takes no plain MIDI bytes */
      midi_to_uart(br);
    for (i = 0; i < 16 && br->snd_midi; ++i) { /* sustain off, all notes off */
      static const uint8_t off[4] = {0x40, 0, 0x7B, 0};
      midi_out(br, (uint8_t)(0xB0u | i));
      for (b = 0; b < 4 && br->snd_midi; ++b)
        midi_out(br, off[b]);
    }
    if (smart && br->snd_midi)
      raw_write(br, 0x331, 0xFF);
  }
  if (br->cfg.card == ISA8888_CARD_GENERIC) {
    if (br->snd_psg)
      for (n |= 2, i = 0; i < 4; ++i)
        raw_write(br, br->snd_psg, (uint8_t)(0x9Fu | (i << 5)));
    if (br->snd_cms)
      for (n |= 4, i = 0; i < 2; ++i) { /* each SAA1099: register 1Ch, sound off */
        raw_write(br, (uint16_t)(br->snd_cms + 2u * i + 1u), 0x1C);
        raw_write(br, (uint16_t)(br->snd_cms + 2u * i), 0);
      }
    if (br->snd_opl_used)
      for (b = 0; b < 2; ++b)
        for (i = 0; i < 10; ++i) {
          uint8_t k = br->snd_opl_key[b][i];
          if (!(i < 9 ? k & 0x20u : k & 0x1Fu))
            continue;
          n |= 8;
          raw_write(br, (uint16_t)(0x388u + 2u * b), (uint8_t)(i < 9 ? 0xB0u + i : 0xBDu));
          (void)raw_read(br, 0x388); /* the chip needs a moment */
          raw_write(br, (uint16_t)(0x389u + 2u * b), (uint8_t)(i < 9 ? k & ~0x20u : k & 0xE0u));
          for (w = 0; w < 6; ++w)
            (void)raw_read(br, 0x388);
        }
    /* end on a card read: a config access may follow (rule 6) */
    if (br->snd_last_w && br->cfg.n_ranges)
      (void)raw_read(br, br->cfg.ranges[0].guest_first);
    br->snd_last_w = 0;
  }
  if (n)
    logf_(br, ISA8888_LOG_INFO, "exit: sound parts silenced:%s%s%s%s", n & 1 ? " MIDI" : "", n & 2 ? " Tandy" : "",
          n & 4 ? " CMS" : "", n & 8 ? " AdLib" : "");
  if (br->stats.midi_irqs)
    logf_(br, ISA8888_LOG_INFO, "MIDI port: %u interrupts to the game (IRQ %d), %u looks at the port for them",
          (unsigned)br->stats.midi_irqs, br->cfg.midi_irq, (unsigned)br->stats.midi_looks);
  if (br->stats.joy_samples)
    logf_(br, ISA8888_LOG_INFO, "joystick: measured %u times, %u us on average, %u us at most; %u more answered from the last one",
          (unsigned)br->stats.joy_samples, (unsigned)(br->stats.joy_us / br->stats.joy_samples),
          (unsigned)br->stats.joy_max_us, (unsigned)br->stats.joy_reused);
}

/* ------------------------------------ the MIDI port's interrupt (midi_irq)

   In the MPU-401's intelligent mode the port keeps the time: it interrupts the
   game when it wants the next event of a track.  Its interrupt line is on while
   a byte waits for the game, and the status port says the same (331h bit 7 =
   0), so the bridge reads that and needs no wire: a PicoGUS drives the line in
   its MIDI mode only, but has the port in every mode.

   A game gets one interrupt for each change to on.  When it takes a byte the
   port may put the next one there at once: off and on again, too short to see.
   So a byte that still waits after a read counts as a new one, unless the last
   command is one with a two-byte answer. */

#define MIDI_AWAKE_US 100000u /* a port that does not play is looked at for so long after the last access */

static int midi_has(const isa8888_bridge *br) {
  return br->cfg.midi_irq >= 0 && br->host.raise_irq && !br->dead && (!br->midi_uart || br->midi_line) && map_port(br, 0x331, NULL);
}

static void midi_set(isa8888_bridge *br, int waits, int fresh) {
  if (br->midi_line && (!waits || fresh)) {
    br->midi_line = 0;
    if (br->host.lower_irq)
      br->host.lower_irq(br->host.ctx, (unsigned)br->cfg.midi_irq);
  }
  if (waits && !br->midi_line) {
    br->midi_line = 1;
    br->stats.midi_irqs++;
    br->host.raise_irq(br->host.ctx, (unsigned)br->cfg.midi_irq);
  }
}

static void midi_look(isa8888_bridge *br, int fresh) {
  uint8_t v;
  if (gus_async_busy(br, 0) || br->dead)
    return; /* the card is the upload's; the tick looks again */
  v = raw_read(br, 0x331);
  br->stats.midi_looks++;
  if (!br->dead)
    midi_set(br, !(v & 0x80), fresh);
}

/* a guest write, also one that is held until an upload's end */
static void midi_note(isa8888_bridge *br, uint16_t port, uint8_t val) {
  if (port != 0x331)
    return;
  if (br->midi_uart && val != 0xFF)
    return; /* it takes no other command there */
  br->midi_two = (val >= 0xA0 && val <= 0xA7) || (val >= 0xAB && val <= 0xAF);
  if (val == 0xFF)
    br->midi_uart = br->midi_run = 0;
  else if (val == 0x3F)
    br->midi_uart = 1, br->midi_run = 0;
  else if (val <= 0x2F && (val & 0x0C) == 0x08)
    br->midi_run |= 1;
  else if (val <= 0x2F && (val & 0x0C) == 0x04)
    br->midi_run &= (uint8_t)~1u;
  else if (val == 0x95)
    br->midi_run |= 2;
  else if (val == 0x94)
    br->midi_run &= (uint8_t)~2u;
}

static void midi_after(isa8888_bridge *br, uint16_t port, int write, uint8_t val) {
  int fresh = 0;
  if (port != 0x330 && port != 0x331)
    return;
  /* the answer to the UART command itself still comes with an interrupt */
  if (!midi_has(br) && !(write && port == 0x331 && val == 0x3F && br->cfg.midi_irq >= 0 && br->host.raise_irq && !br->dead && map_port(br, 0x331, NULL)))
    return;
  br->midi_t = br->be.now_us(br->be.ctx);
  if (!write && port == 0x331) {
    midi_set(br, !(val & 0x80), 0);
    return;
  }
  if (!write) {
    fresh = !br->midi_two;
    br->midi_two = 0;
  } else if (port == 0x331) /* these empty its queue first */
    fresh = val == 0xFF || (val <= 0x2F && (val & 0x0C) == 0x08);
  midi_look(br, fresh);
}

static void midi_tick(isa8888_bridge *br) {
  if (midi_has(br) && br->midi_t && (br->midi_run || br->be.now_us(br->be.ctx) - br->midi_t < MIDI_AWAKE_US))
    midi_look(br, 0);
}

int isa8888_midi_poll(isa8888_bridge *br) {
  if (!midi_has(br) || !br->midi_run || br->midi_line)
    return 0;
  midi_look(br, 0);
  return !br->midi_line;
}

/* An even port whose neighbour is next to it on the real bus too. */
static int map_pair(const isa8888_bridge *br, uint16_t port) {
  uint16_t a, b;
  return !(port & 1u) && map_port(br, port, &a) && map_port(br, (uint16_t)(port + 1u), &b) && b == a + 1u;
}

uint16_t isa8888_io_read16(isa8888_bridge *br, uint16_t port) {
  uint16_t v;
  if (br->dead)
    return 0xFFFF;
  if (ne_is_data(br, port)) {
    br->guest_io = 1;
    v = br->ne8 ? ne8_data_read16(br) : raw_read16(br, port);
    br->guest_io = 0;
    br->stats.ne_word_reads++;
    return v;
  }
  if (br->cfg.card == ISA8888_CARD_VGA && map_pair(br, port)) {
    br->guest_io = 1;
    v = raw_read16(br, port);
    br->guest_io = 0;
    return v;
  }
  v = isa8888_io_read(br, port);
  return (uint16_t)(v | ((uint16_t)isa8888_io_read(br, (uint16_t)(port + 1u)) << 8));
}

void isa8888_io_write16(isa8888_bridge *br, uint16_t port, uint16_t val) {
  if (br->dead)
    return;
  if (ne_is_data(br, port)) {
    br->guest_io = 1;
    if (br->ne8)
      ne8_data_write16(br, val);
    else
      raw_write16(br, port, val);
    br->guest_io = 0;
    br->stats.ne_word_writes++;
    return;
  }
  if (br->cfg.card == ISA8888_CARD_VGA && map_pair(br, port)) {
    br->guest_io = 1;
    raw_write16(br, port, val);
    br->guest_io = 0;
    return;
  }
  isa8888_io_write(br, port, (uint8_t)val);
  isa8888_io_write(br, (uint16_t)(port + 1u), (uint8_t)(val >> 8));
}

int isa8888_port_read16(isa8888_bridge *br, uint16_t port, uint16_t *val) {
  if (br->dead || !br->be.port_read16 || !map_pair(br, port))
    return 0;
  br->guest_io = 1;
  *val = raw_read16(br, port);
  br->guest_io = 0;
  return !br->dead;
}

int isa8888_port_write16(isa8888_bridge *br, uint16_t port, uint16_t val) {
  if (br->dead || !br->be.port_write16 || !map_pair(br, port))
    return 0;
  if (br->batching)
    bq_flush(br);
  if (br->batching)
    return 0;
  br->guest_io = 1;
  raw_write16(br, port, val);
  br->guest_io = 0;
  return !br->dead;
}

int isa8888_port_write32(isa8888_bridge *br, uint16_t port, uint32_t val) {
  uint16_t hp, last;
  uint64_t t0;
  int rc;
  if (br->dead || !br->be.port_write32 || (port & 3u) || !map_pair(br, port) || !map_pair(br, (uint16_t)(port + 2u)))
    return 0;
  if (!map_port(br, port, &hp) || !map_port(br, (uint16_t)(port + 3u), &last) || last != hp + 3u || (hp & 3u))
    return 0;
  if (br->batching)
    bq_flush(br);
  if (br->batching)
    return 0;
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_write32(br->be.ctx, hp, val);
  if (r6_track(br))
    br->r6_wpend = 1;
  tr_add(br, 'W', port | 0x10000u, val, t0, br->be.now_us(br->be.ctx) - t0);
  io_time(br, t0);
  if (rc == 0)
    br->stats.port_writes++;
  return !br->dead;
}

int isa8888_port_write_batch(isa8888_bridge *br, const isa8888_port_op *ops, unsigned n) {
  isa8888_port_op o[ISA8888_POST_MAX];
  unsigned i;
  uint16_t last;
  uint64_t t0;
  int rc;
  if (br->dead || br->batching || !br->be.port_batch || !n || n > ISA8888_POST_MAX)
    return 0;
  for (i = 0; i < n; ++i) {
    const unsigned w = ops[i].width;
    o[i] = ops[i];
    if ((w != 2 && w != 4) || (ops[i].port & (w - 1u)) || !map_port(br, ops[i].port, &o[i].port) ||
        !map_port(br, (uint16_t)(ops[i].port + w - 1u), &last) || last != o[i].port + w - 1u ||
        (o[i].port & (w - 1u)))
      return 0;
  }
  t0 = br->be.now_us(br->be.ctx);
  rc = br->be.port_batch(br->be.ctx, o, n);
  if (r6_track(br))
    br->r6_wpend = 1;
  tr_add(br, 'B', n, (uint32_t)rc, t0, br->be.now_us(br->be.ctx) - t0);
  io_time(br, t0);
  if (rc == 0) {
    br->stats.port_writes += n;
    br->stats.batches++;
    br->stats.batch_ops += n;
  } else {
    warn_once(br, 0x4000u, "port batch failed: the writes in it may not have reached the card");
  }
  return 1;
}

void isa8888_io_write(isa8888_bridge *br, uint16_t port, uint8_t val) {
  if (joy_is(br, port)) {
    br->guest_io = 1;
    joy_write(br);
    br->guest_io = 0;
    return;
  }
  snd_note(br, port, val);
  midi_note(br, port, val);
  if (gus_async_hold(br, port, val))
    return;
  if (br->dead)
    return;
  br->guest_io = 1;
  if (br->cfg.card == ISA8888_CARD_GUS)
    gus_write(br, port, val);
  else if (br->cfg.card == ISA8888_CARD_SB)
    sb_write(br, port, val);
  else if (br->cfg.card == ISA8888_CARD_NE2K)
    ne_write(br, port, val);
  else
    raw_write(br, port, val);
  if (!br->xf_run) /* a kick can leave the bridge to the upload */
    br->guest_io = 0;
  midi_after(br, port, 1, val);
}

void isa8888_dma_mask_event(isa8888_bridge *br, unsigned ch, int masked) {
  if (br->cfg.dma < 0)
    return;
  if (br->cfg.dma16 >= 0 && br->ses.on && br->ses.xfer && br->ses.w16 &&
      (ch == (unsigned)br->cfg.dma || ch == (unsigned)br->cfg.dma16)) {
    /* the start found both of the guest's channels masked: the one it
       unmasks now is the transfer's */
    if (br->dead)
      return;
    if (!masked && br->ses.masked && !br->ses.x_unmasked)
      br->ses.gch = ch;
    if (ch == ses_gch(br))
      ses_mask(br, masked);
    return;
  }
  if (ch != (unsigned)br->cfg.dma)
    return;
  gus_uploads_done(br); /* the guest sets the channel up anew */
  if (br->dead)
    return;
  if (br->cfg.card == ISA8888_CARD_GUS) {
    if (!masked && br->gus_kick_pending)
      gus_run_transfer(br, br->gus_kick_val);
  } else if (br->cfg.card == ISA8888_CARD_SB) {
    sb_run *r = &br->run;
    if (br->ses.on) {
      ses_mask(br, masked);
      return;
    }
    if (!r->active || r->silence)
      return;
    if (masked) {
      /* The guest stopped the channel under a running transfer.  Rule 5:
         no finish while the card may ask; it hears silence instead.  A
         paused card is idle, a stopping one finishes its last block. */
      r->wait_unmask = 1;
      if (!r->paused && !r->stopping)
        sb_hold(br);
    } else if (r->wait_unmask && !r->paused && !r->stopping) {
      sb_arm_segment(br);
    } else if (r->stopping) {
      r->wait_unmask = 0;
    }
  }
}

/* An extra status poll between ticks (gus irq poll us): a wave IRQ reaches
   the guest sooner.  Duke 3D streams through rollover voices, which play on
   past their end until the guest's handler moves them (2026-12-12 trace:
   10 ms buffers, IRQ seen up to 2 emulated ms late by the 2 ms tick poll). */
void isa8888_poll_irq(isa8888_bridge *br) {
  if (br && gus_async_busy(br, 0))
    return;
  if (br && !br->dead && br->cfg.card == ISA8888_CARD_NE2K && br->cfg.irq >= 0) {
    if (br->be.busy && br->be.busy(br->be.ctx))
      return;
    br->stats.irq_polls++;
    ne_poll(br);
    return;
  }
  if (!br || br->dead || br->cfg.card != ISA8888_CARD_GUS || br->cfg.irq < 0)
    return;
  br->stats.irq_polls++;
  gus_poll_status(br);
}

void isa8888_set_irq_line(isa8888_bridge *br, int on) { br->irq_line = on; }

int isa8888_irq_look(isa8888_bridge *br) {
  uint8_t s;
  if (!br)
    return 0;
  if (gus_async_busy(br, 0))
    return 2;
  if (br->dead || br->cfg.irq < 0)
    return 0;
  if (br->cfg.card == ISA8888_CARD_NE2K) {
    if ((br->be.busy && br->be.busy(br->be.ctx)) || br->ne_page != 0)
      return 2;
    br->stats.irq_polls++;
    ne_poll(br);
    return !br->dead && br->ne_irq_level;
  }
  if (br->cfg.card != ISA8888_CARD_GUS)
    return 0;
  br->stats.irq_polls++;
  s = raw_read(br, (uint16_t)(br->cfg.base + GUS_IRQSTAT));
  if (br->dead)
    return 0;
  gus_update_irq(br, (uint8_t)(br->gus_irq_latch ? s | 0x80 : s));
  /* the card's own: the bridge's latch does not hold the wire */
  return !(s & 0xEFu) ? 0 : (br->gus_4c & 0x04) && (br->gus_mixctl & 0x08) ? 1 : 3;
}

void isa8888_tick(isa8888_bridge *br) {
  if (gus_async_busy(br, 0))
    return; /* the card is the upload's */
  if (br->dead)
    return;
  gus_deferred_start(br, 0);
  if (br->xf_run || br->dead)
    return;
  if (br->cfg.card == ISA8888_CARD_GUS)
    gus_tick(br);
  else if (br->cfg.card == ISA8888_CARD_NE2K)
    ne_tick(br);
  else if (br->cfg.card == ISA8888_CARD_SB) {
    sb_service(br);
    ses_service(br);
  }
  midi_tick(br);
}

void isa8888_quiesce(isa8888_bridge *br) {
  br->df_on = br->df_pio = 0;
  gus_async_busy(br, 1);
  if (br->ses.on) {
    /* session ring (vii): stop the card with the channel live, last access
       a read, then the one finish */
    br->run.active = 0;
    ses_exit(br);
  }
  /* Rule 5: a playing (or held) card is stopped while its channel is live. */
  if (br->cfg.card == ISA8888_CARD_SB && br->run.active && !br->run.silence)
    sb_card_stop(br, "emulator letting go of the card");
  ddma_finish(br);
  d16_card_off(br);
  /* Rule 6: never leave a card write as the last cycle (the next process's
     first config read would follow it: the 16:28 freeze). */
  if (!br->dead)
    r6_guard(br, "letting go of the card");
  br->run.active = 0;
  br->gus_kick_pending = 0;
}

void isa8888_finish_upload(isa8888_bridge *br) { gus_uploads_done(br); }
int isa8888_is_dead(const isa8888_bridge *br) { return !br->xf_run && br->dead; }
unsigned isa8888_sb_guest_dma(const isa8888_bridge *br) { return ses_gch(br); }
uint32_t isa8888_sb_ring_lag(const isa8888_bridge *br) { return br->ses.xfer ? br->ses.lag : 0u; }
int isa8888_sb_ring_tap(const isa8888_bridge *br, uint64_t j, uint64_t *view) {
  const sb_ses *z = &br->ses;
  if (view)
    *view = z->reported;
  if (!br->tap || !z->on || !z->xfer)
    return -2;
  if (j < z->tap_from || j >= z->tap_to)
    return -1;
  return br->tap[j & 0xFFFFu];
}
int isa8888_sb_ring_tap_slot(const isa8888_bridge *br, uint64_t k, uint32_t slot, int64_t *off, uint64_t *view) {
  const sb_ses *z = &br->ses;
  uint64_t want, j;
  int64_t d;
  if (off)
    *off = 0;
  if (view)
    *view = z->reported;
  if (!br->tap || !z->on || !z->xfer || !z->len)
    return -2;
  /* the ring slot the bridge's clock expects for byte k, and the card's
     actual slot: the difference, taken within half a ring */
  want = z->s0 + k; /* k counts the card's bytes, the lag's silence included */
  d = (int64_t)((slot + (uint64_t)z->len - ses_slot(z, want)) % z->len);
  if (d >= (int64_t)(z->len / 2u))
    d -= (int64_t)z->len;
  /* 2026-12-13 (ST3 sim "+0 at the first, -72 at the last" in every
     transfer): the offset is set before this return.  A card D bytes behind
     plays D bytes from before s0 first (the previous transfer's last bytes,
     which s0 = old s0 + n puts there); those used to report 0. */
  if (off)
    *off = d;
  if ((int64_t)k + d < (int64_t)z->lag)
    return -1;
  j = (uint64_t)((int64_t)k + d) - z->lag;
  if (j < z->tap_from || j >= z->tap_to)
    return -1;
  return br->tap[j & 0xFFFFu];
}
uint32_t isa8888_sb_ring_xfer_id(const isa8888_bridge *br) { return br->stats.sb_ses_starts; }
void isa8888_sb_ring_debug(isa8888_bridge *br, char *buf, unsigned n) {
  const sb_ses *z = &br->ses;
  uint64_t c = ses_card_bytes(br, br->be.now_us(br->be.ctx));
  snprintf(buf, n, "c=%llu (ring %u) s0=%llu s0b=%llu fed_to=+%lld sil_to=+%lld irq_n=%u card_n=%u map_j0=%llu masked=%d clocking=%d",
           (unsigned long long)c, (unsigned)(c % (z->len ? z->len : 1u)), (unsigned long long)z->s0,
           (unsigned long long)z->s0b, (long long)(z->fed_to - c), (long long)(z->sil_to - c), z->irq_n, z->card_n,
           (unsigned long long)z->map_j0, z->masked, z->clocking);
}

int isa8888_gus_uploads_ddma(const isa8888_bridge *br) {
  return br && br->cfg.card == ISA8888_CARD_GUS && br->dma_ok && br->cfg.gus_upload_ddma;
}

void isa8888_get_stats(const isa8888_bridge *br, isa8888_stats *out) {
  *out = br->stats;
}

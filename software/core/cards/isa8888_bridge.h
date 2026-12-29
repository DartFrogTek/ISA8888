/* SPDX-License-Identifier: MIT */
/*
 * isa8888_bridge - emulator-agnostic core that lets a DOS emulator talk to a
 * real ISA card behind the ISA8888 (IT8888) bridge through the it8888vdma
 * Windows driver.
 *
 * The core is plain C99, single threaded, and knows nothing about DOSBox or
 * Windows.  It is driven from the emulator thread through three entry points
 * (io_read / io_write / tick) plus the 8237 mask notifications, and it reaches
 * the outside world through two small tables of callbacks:
 *
 *   isa8888_backend  - the real hardware (DeviceIoControl on \\.\IT8888VDMA)
 *   isa8888_host     - the emulator (guest RAM, emulated 8237, emulated PIC)
 *
 * See ../README.md for the design and the bring-up rules it enforces.
 */
#ifndef ISA8888_BRIDGE_H
#define ISA8888_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_MAX_RANGES 16
#define ISA8888_DMA_MAX 65536u
/* Real ports of the IT8888's DDMA slave registers after the driver's init. */
#define ISA8888_DDMA_REG_FIRST 0x8380u
#define ISA8888_DDMA_REG_LAST 0x83FFu
/* The DDMA registers sit at alias + 380h-3FFh for whichever 4 KB alias block
   the bridges forward (8000h by default, A000h on the DL380 Gen10).  Same
   definitions as include/isa8888/safety.h, which the emulator build does not
   copy. */
#ifndef ISA8888_IS_DDMA_REG
#define ISA8888_IS_DDMA_REG(p) \
  ((unsigned)(p) >= 0x1000u && ((unsigned)(p) & 0x0FFFu) >= 0x380u && ((unsigned)(p) & 0x0FFFu) <= 0x3FFu)
#define ISA8888_IS_DDMA_BASE(b) \
  ((unsigned)(b) >= 0x1000u && ((unsigned)(b) & 0x0FFFu) >= 0x380u && ((unsigned)(b) & 0x0FFFu) <= 0x3F0u)
#define ISA8888_ALIAS_VALID(a) \
  ((unsigned long)(a) >= 0x1000ul && (unsigned long)(a) <= 0xF000ul && ((unsigned long)(a) & 0x0FFFul) == 0)
#endif

enum isa8888_card {
  ISA8888_CARD_GENERIC = 0, /* port passthrough only */
  ISA8888_CARD_GUS = 1,     /* GF1: DMA sample upload, IRQ from status port */
  ISA8888_CARD_SB = 2,      /* Sound Blaster DSP: 8-bit DMA playback */
  ISA8888_CARD_VGA = 4,     /* a VGA card: ports only here, word accesses go out as one
                               bus access; the glue has its memory and BIOS */
  ISA8888_CARD_NE2K = 3     /* NE2000 (DP8390): PIO only, 16-bit data port,
                               guest IRQ from a polled ISR & IMR */
};

enum isa8888_log_level {
  ISA8888_LOG_ERROR = 0,
  ISA8888_LOG_WARN = 1,
  ISA8888_LOG_INFO = 2,
  ISA8888_LOG_DEBUG = 3,
  ISA8888_LOG_STATS = 4  /* frequent per-transfer numbers: trace only, no disk commit */
};

/* One guest port range and the host port its first port maps to. */
typedef struct isa8888_port_range {
  uint16_t guest_first;
  uint16_t guest_last;
  uint16_t host_first;
} isa8888_port_range;

typedef struct isa8888_config {
  int card; /* enum isa8888_card */
  uint16_t base; /* guest base port of the card (0x240 GUS, 0x220 SB) */
  int irq;       /* guest IRQ to raise, -1 = none */
  int dma;       /* guest/real 8-bit DMA channel (1 or 3), -1 = none */
  int dma16;     /* sb ring, a Sound Blaster 16: 5 = the guest may play 16-bit sound over
                    DMA 5 (BLASTER H5).  The card plays it over its own DMA 5 when the
                    backend has dma16_open and the card takes it in mixer 81h (each
                    change between 8 and 16 bits then finishes the ring and arms it on
                    the other channel), else over `dma`.  -1 = none */
  int midi_irq;  /* guest IRQ of a MIDI port at 330h/331h in its intelligent mode, -1 (default) = none */

  isa8888_port_range ranges[ISA8888_MAX_RANGES];
  int n_ranges;

  /* GUS upload: the proven "arm, kick, wait, finish" sequence, run to
     completion inside the kick write with no other bridge access. */
  uint32_t ddma_rate;        /* DDMA bytes/s; the first TC poll waits for the
                                transfer to end at this rate, so keep it at or
                                above the real rate (0 = 120000) */
  uint32_t dma_settle_ms;    /* least wait before the first TC poll (0 = 1) */
  uint32_t dma_poll_ms;      /* TC poll interval (0 = 1) */
  uint32_t dma_min_gap_ms;   /* least host time from a finish to the next arm (0 = 2) */
  uint32_t dma_max_uploads;  /* GUS: stop arming after this many uploads (0 = no limit) */
  uint32_t dma_timeout_ms;   /* give up waiting for TC (0 = 3000) */
  /* GUS DDMA uploads: 1 = the guest runs on during an upload, when the host has
     job_start (2026-12-23: 83 uploads of 4 ms a second in Doom, a third of the
     time).  The card sees the same cycles in the same order: from the kick to
     the finish only the upload's own TC polls.  The guest's port writes wait in
     a queue, its reads (and a full queue) wait for the end.  0 = the guest
     stands still, as before.
     With be.arm_ready (a floppy controller on the same ISA8888) an upload that
     comes during a floppy track waits for the track's end on its own: the data
     is copied at the kick, the guest runs on and uses the card, and sees the
     upload as still running.  It waits only for what needs the upload: a write
     to 41h, 42h or 4Ch, a change of the 8237 channel, a DRAM access in the
     upload's range, or the start of a voice that plays from it. */
  int gus_async;

  /* GUS: read the IRQ status port once every this many ticks (1 tick = 1 ms
     of emulated time).  Every read is a driver round trip, so polling every
     tick can eat the emulator's whole time slice (0 = 2). */
  uint32_t status_poll_ticks;

  /* NE2000: the slot the card is in.  0 = ask the card (an RTL8019 tells an
     8-bit slot by its PROM; other chips are taken for 16-bit), 8 or 16 = as
     told.  In an 8-bit slot, for example on a backplane fed through the 8-bit
     half of the connector, the bridge keeps the card in byte mode and shows
     the guest the 16-bit card its driver expects. */
  int ne_bus;

  /* GUS: send the guest's IRQ/DMA latch writes (base+0Bh) to the card.  Off:
     the card keeps its own IRQ/DMA setup, as in the proven tests. */
  int gus_pass_latches;
  /* GUS: send the guest's DMA kick unchanged.  Off: rate bits and DMA IRQ
     enable are cleared on the card, as in the proven 01h kick. */
  int gus_raw_kick;
  /* GUS rule 6 (2026-12-14, default off): after a card write, one read of
     base+6 (IRQ status: no side effect, the bridge's own status poll) before
     the next DDMA arm, and one after the GF1 reset at exit, so the driver's
     rule 6 check sees a read.  No wait after it: the 23:42 GUS run had a
     config cycle straight after a card write 2345 times with no wedge.  For
     the driver's refuse mode in GUS, set its gap to 0 (`safety gap=0`). */
  int gus_rule6_read;
  /* GUS DMA uploads: 0 = PIO (the CPU writes DRAM byte by byte, no DDMA;
     default), 1 = DDMA (locked the PC at Doom's upload rate on 2026-12-11). */
  int gus_upload_ddma;
  /* GUS with gus_upload_ddma: uploads of at most this many bytes go by PIO
     (0 = none).  A DDMA upload takes at least dma_settle_ms plus
     dma_min_gap_ms, 3 ms, whatever its size, and a game that polls for its end
     does nothing else then: Duke Nukem 3D sends 200 to 400 uploads of about
     100 bytes a second (2026-12-25: slow on real DOS). */
  uint32_t gus_pio_max;
  /* GUS PIO while another card has the DMA for long (be.dma_busy): larger
     uploads go out in slices of this many us from isa8888_tick, with as long a
     rest after each, and the guest goes on; it gets the end of the upload after the last.
     0 (default) = in one go. */
  uint32_t gus_pio_slice_us;
  /* GUS PIO: set the DRAM address with one 16-bit write to base+104h (the
     IT8888 splits it into 104h then 105h for the 8-bit card) instead of two
     byte writes.  Needs backend port_write16.  Default on for GUS (proven on
     hardware 2026-12-11). */
  int gus_pio_word;
  /* GUS PIO: one 32-bit write to base+104h per byte: 104h address low, 105h
     address high (executes 43h), 106h filler 0 (no GF1 write port), 107h data.
     One PCI I/O transaction per byte instead of two.  Needs batches or backend
     port_write32.  Default on for GUS (io-timing check 2026-12-11: 9.5 us per
     byte instead of 15). */
  int gus_pio_dword;
  /* Trace every guest IRQ raise/lower with the 2x6 status, reads of reg 8Fh
     and timer control writes (trace file only, not committed per line). */
  int gus_irq_trace;
  /* GUS PIO: 1 = write every byte (no skipping of bytes the card already
     holds); 1 = read back first/middle/last byte of each upload <= 512. */
  /* GUS: minimum real time (us) after a guest write that executes a voice
     register (00h-0Dh, at base+105h) before the next guest write to
     base+102h..105h.  The PicoGUS misses voice stops written in a burst
     (2026-12-11, attract-mode drone).  0 = off; DOSBox-X default 50 (100 and 50 both proven drone-free). */
  uint32_t gus_reg_gap_us;
  uint32_t gus_watch_ms;   /* GUS: sample rollover voice positions every this many ms (0 = off) */
  /* GUS PIO uploads in batches of port writes (one driver call per batch)
     when the backend has port_batch.  1 = off (gus batch = off). */
  int gus_batch_off;
  int gus_pio_noskip;
  int gus_pio_verify;

  /* SB streaming */
  uint32_t sb_run_max;       /* max bytes per DDMA arm in auto-init (0 = 32768) */
  uint32_t sb_slack;         /* spare bytes armed past the run (0 = 2048) */
  uint32_t sb_single_guard_us; /* wait past predicted end of a single-cycle
                                  block before finishing (0 = 3000) */
  /* SB session ring (2026-12-13, bridge option (a)): the IT8888 channel is
     armed ONCE per session as an 8237 auto-init ring over a fixed host
     buffer, right after the guest's first 40h xx (time constant) has reached
     the card - the point every proven run armed at - and stays armed until
     the emulator lets go of the card.  No DDMA call (config cycle or DDMA
     window access) happens between that arm and the exit finish; the card's
     8-bit DMA is fed by writing the guest's stream into the host ring ahead
     of the card.  A guest that starts playback without a 40h first gets the
     arm at its start command instead ("late arm").  Needs the backend's
     ddma_arm_ring.  0 = segments (finish + arm per segment, behind the
     gates). */
  int sb_ring;
  /* Session ring: guest IRQs from time only.  0 (default): the card's own
     block IRQ, read from mixer 82h bit 0 near each expected block end
     (the guest's mixer index is put back), with time as the fall-back. */
  int sb_irq_time;
  /* Session ring (2026-12-14, default 0, NOT YET RUN ON THE CARD): after each
     game access to the mixer data port (2x5) while the card is in a
     transfer, put the card's mixer index back to 82h (one bridge write of
     2x4, then the usual read of base+0), so the block-end polls go on.  The
     game's next 2x5 access without its own 2x4 write is re-pointed first,
     as today.  0: polls are skipped until the card is idle (IRQs from time). */
  int sb_mixer_restore;  /* DOSBox-X default true since 2026-12-14 (proven); 0 here in a zeroed cfg */
  /* sb ring (2026-12-14, NOT YET RUN ON THE CARD): the position clock runs at
     the PicoGUS v4.1.1 firmware rate for the time constant (its 44.1 kHz
     resampler, rateratio = ((1e6/interval) << 12) / 44100, interval
     (256-tc) us, x2 per frame when mixer 0Eh bit 1 was set at the start
     command), steered from fresh card IRQs (EWMA, anchors at least 1 s apart,
     +-0.5 %); a block end is counted as merged only when the estimate is more
     than one block plus the late window past it.  0: the nominal 1e6/(256-tc)
     and the old merge rule (A/B).  DOSBox-X default true. */
  int sb_clock_steer;
  /* sb ring (2026-12-14, NOT YET RUN ON THE CARD): at exit, after the finish
     with the card idle, put mixer 0Eh back to mono (the game's last 0Eh with
     bit 1 cleared) when the game set SB Pro stereo: a DSP reset does not
     clear it, and a later mono program that never writes 0Eh would play on a
     card left in stereo.  Index 0Eh, value, index 82h, each write followed by
     a read of base+0 (the tool's stereo restore, proven 3 times 2026-12-14).
     DOSBox-X default true. */
  int sb_mixer_0e_restore;
  /* Session ring: host ring length in bytes (0 = 32768; at most the host
     DMA buffer).  Independent of the guest's block size. */
  uint32_t sb_ring_len;
  /* Rule 6 (2026-12-13): off-bus wait after the guard read of base+0Ch before
     a DDMA call.  Every clean read-then-config on hardware had 12-20 ms there;
     a guard read 4.5 ms before a config cycle did not stop the wedge.  Each
     DDMA arm/finish after a card write pays it (segments mode arms often, the
     ring once).  0 = default 10000 us; set ISA8888_SB_GUARD_GAP_NONE for none. */
  uint32_t sb_guard_gap_us;
#define ISA8888_SB_GUARD_GAP_NONE 0xFFFFFFFFu
  /* Stop at the first card port access that takes this long (us): finish
     any DDMA channel, then no more card access (the guest reads FFh, hears
     silence).  The IT8888 retrying a cycle is how both 2026-12-12 freezes
     began.  0 = off.  Default 20000 for sb, 0 for gus and generic. */
  uint32_t slow_stop_us;
  /* sb ring, auto-init: the guest's data reaches the card this many us after
     the guest's 8237 position says (0 = none).  At most one block, or half of
     the guest's buffer when that has 8 blocks or more. */
  uint32_t sb_lag_us;
  /* with sb_lag_us: 1 = a byte that the guest's 8237 has passed is final, as on
     a real card, so a game may write the half it has just heard at once.  The
     lag then only covers the time between two looks (real DOS, 1 ms).  0 = the
     guest's data is read again until the card takes it (DOSBox-X: a game that
     comes late still gets its data in). */
  int sb_lag_final;
  /* sb ring, auto-init, with sb_lag_us over one block: a guest that looks at
     its 8237 late still sees every block (see ses_hold).  0 = off. */
  uint32_t sb_hold;
  /* sb ring: the bridge acknowledges the card's block IRQ itself (2xEh read)
     the moment it sees mixer 82h bit 0; the game's own 2xEh reads during a
     transfer are answered here (7Fh, no card access) unless it is waiting
     for a DSP reply.  For a card that holds its next block until the ack
     (a guess from the 21:50 run: 72 card IRQs/s instead of 87).  0 = off. */
  uint32_t sb_self_ack;
  /* sb, AdLib at 388h: 1 = every 388h status read goes to the card.  0 (the
     default): only while the game has an OPL timer running (detection);
     otherwise the bridge answers the card's own timers-off status, learned
     from the first 388h read (sent to the card): 06h on an OPL2 build, 00h
     on the owner's picogus-sb-dbopl3 (2026-12-13, sb-step-test 8).
     Doom reads the status about 24 times per register write as a delay. */
  uint32_t sb_opl_card_status;
  /* sb, AdLib: 1 = send every OPL write as the game makes it.  0 (the
     default): skip what cannot change the chip - a data write of the value
     the register already holds (timer registers 2-4 and test register 1 are
     always sent), and a register select the card already has (the select is
     sent just before the next data write that needs it).  2026-12-13: a
     card write during SB DMA wedged the IT8888 about once per 100k writes
     (mixer and OPL alike), so every write not sent is one less chance. */
  uint32_t sb_opl_all_writes;
  /* sb opl log (2026-12-13, Doom music silent on the card): log the first N
     guest OPL data writes (bank, register, value, sent or skipped). 0: none. */
  uint32_t sb_opl_log;
  uint32_t sb_dsp_log;   /* log the guest's first N DSP commands and resets, with the ring's state */
  uint32_t sb_tap;       /* backend=sim: record each byte as the guest's emulated 8237 moves past it
                            (what a real 8237 would have fetched then), for isa8888_sb_ring_tap */
  /* sb mixer fm / sb mixer voice (2026-12-13: Doom's AdLib music on the card
     was far below its sound effects): written once to the card's mixer
     (26h FM, 04h voice) at the game's first SB access, while the card is
     idle (no DMA), each write followed by a read of base+0.  Value + 1;
     0 = leave the card's value. */
  uint32_t sb_mixer_fm, sb_mixer_voice;
  /* sb (2026-12-13, boot 05:33:21): every card write is followed at once by
     a read of base+0 (real 8220h, the OPL status: side-effect free, 1.2 M
     reads during DMA clean).  sb-step-test 7 opl=2000 oplread=2 sent
     600 000 OPL writes during DMA in exactly the pattern select, read 8220,
     data, read 8220 with no wedge (about 7 expected at the old rate of one
     per ~80 000 writes with no read between).
     sb_opl_read_after_write (default 1): every OPL write, always, and the
     select is then always sent with its data (the tested pattern; a skipped
     select would put the data write right after a read of a different
     pair, which was not tested).  A data write of an unchanged value is
     still skipped together with its select (the whole pair).
     sb_read_after_write_dma (default 1): every other card write while the
     card is in a transfer (the game's DSP commands and mixer writes, the
     game's mixer index put back for it, the bridge's DAh or DSP reset at
     exit). */
  uint32_t sb_opl_read_after_write;
  uint32_t sb_read_after_write_dma;
} isa8888_config;

/* Emulated 8237 channel as the core needs to see it (8-bit channels). */
typedef struct isa8888_dma_state {
  uint32_t page_base;  /* physical address of the 64 KB page (is16: 128 KB) */
  uint16_t base_addr;  /* a 16-bit channel: words, as the registers have it */
  uint16_t cur_addr;
  uint16_t base_count; /* programmed count (bytes - 1) */
  uint16_t cur_count;  /* remaining count (bytes - 1) */
  uint8_t masked;
  uint8_t autoinit;
  uint8_t decrement;   /* address decrement mode (not supported for DDMA) */
  uint8_t dir;         /* 0 verify, 1 ISA->RAM (8237 "write"), 2 RAM->ISA ("read") */
  uint8_t tc;          /* terminal count status bit */
  uint8_t is16;
} isa8888_dma_state;

/* One port write in a batch (host port numbers). */
typedef struct isa8888_port_op {
  uint16_t port;
  uint8_t width; /* 1, 2 or 4 */
  uint8_t reserved;
  uint32_t value;
} isa8888_port_op;
#define ISA8888_BATCH_MAX 4096u

/* Real hardware.  Every function returns 0 on success. */
typedef struct isa8888_backend {
  void *ctx;
  int (*port_read)(void *ctx, uint16_t port, uint8_t *val);
  int (*port_write)(void *ctx, uint16_t port, uint8_t val);
  /* Optional: one 16-bit I/O read (low byte from port, high from port+1). */
  int (*port_read16)(void *ctx, uint16_t port, uint16_t *val);
  /* Optional: one 16-bit I/O write (low byte to port, high to port+1). */
  int (*port_write16)(void *ctx, uint16_t port, uint16_t val);
  /* Optional: one 32-bit I/O write (bytes to port..port+3, low first). */
  int (*port_write32)(void *ctx, uint16_t port, uint32_t val);
  /* Size of the <16 MB host DMA buffer (allocates it if needed), 0 = none. */
  uint32_t (*dma_buf_size)(void *ctx);
  int (*dma_write)(void *ctx, uint32_t off, const uint8_t *data, uint32_t n);
  /* Program + unmask a RAM->ISA DDMA transfer of `count` bytes from buffer
     offset 0.  `deadline_us` (0 = none) is a watchdog: if the core has not
     called ddma_finish by then the backend must finish on its own. */
  int (*ddma_arm_start)(void *ctx, unsigned ch, uint32_t count,
                        uint64_t deadline_us);
  /* Mask + master clear (posted writes only).  *gone = 1 if the IT8888 did
     not answer afterwards; the bridge must then stop touching it. */
  int (*ddma_finish)(void *ctx, int *gone);
  /* Optional: what the driver reported at the last finish (config-read
     retries, cfg 54h retry/discard overflow bits, cfg 04h). */
  void (*finish_info)(void *ctx, uint32_t *retries, uint32_t *cfg54,
                      uint32_t *cmdstat);
  uint64_t (*now_us)(void *ctx);
  void (*sleep_ms)(void *ctx, uint32_t ms);
  /* Optional: wait this many microseconds exactly (busy wait). */
  void (*spin_us)(void *ctx, uint32_t us);
  /* Optional: n (<= ISA8888_BATCH_MAX) port writes in order, in one driver
     call (it8888vdma IOCTL_IT8888_PORT_BATCH).  NULL when the driver lacks it. */
  int (*port_batch)(void *ctx, const isa8888_port_op *ops, unsigned n);
  /* Optional: program + unmask a RAM->ISA DDMA transfer of `count` bytes
     from buffer offset 0 with 8237 auto-initialize: at terminal count the
     channel reloads address and count and keeps serving DREQ until
     ddma_finish.  No watchdog deadline (a stalled emulator leaves the card
     looping the buffer, which is not the single-cycle TC hazard). */
  int (*ddma_arm_ring)(void *ctx, unsigned ch, uint32_t count);
  /* Optional: after a slow card access, refuse every later driver call
     (port, DDMA, config, the close's finish and guard read).  Host-memory
     calls made before it still went through. */
  void (*stop_all)(void *ctx);
  /* Optional: 1 = a port access now would wait for another card on the same
     ISA8888 (isa8888_share).  The bridge leaves its own polls out then. */
  int (*busy)(void *ctx);
  /* Optional: 1 = ddma_arm_start would not wait for another card's transfer
     now; 0 = it would, and the next turn is kept for it.  Ask again until 1. */
  int (*arm_ready)(void *ctx);
  /* Optional, with arm_ready: asked when the guest cannot run on before the
     upload that waits.  1 = the other card's transfer cannot end while this
     program waits (DOS: the game's interrupt handler runs inside the floppy
     driver's own wait), so the upload goes by port writes.  NULL = 0. */
  int (*arm_stuck)(void *ctx);
  /* Optional (2026-12-14): how the last ddma_arm_ring set 8237 auto-init, for
     the "SB ring: armed" log line.  NULL = not reported. */
  const char *(*ddma_ring_path)(void *ctx);
  /* Optional (2026-12-16, isa8888_floppy): the ISA->RAM direction.
     dma_read copies n bytes out of the host DMA buffer.  dma_isa_offset
     gives a buffer offset where `count` bytes stay inside one 64 KB
     physical page (the 8237 address counter is 16 bits), 0xFFFFFFFF if
     none.  ddma_arm_read programs channel `ch` ISA->RAM for `count` bytes
     at buffer offset `off`, single cycle, and unmasks it; `deadline_us` as
     in ddma_arm_start.  The transfer ends with ddma_finish.  NULL when the
     backend cannot (the bridge never uses these). */
  int (*dma_read)(void *ctx, uint32_t off, uint8_t *data, uint32_t n);
  uint32_t (*dma_isa_offset)(void *ctx, uint32_t count);
  int (*ddma_arm_read)(void *ctx, unsigned ch, uint32_t off, uint32_t count,
                       uint64_t deadline_us);
  /* Optional, for floppy writes and formats: the same as ddma_arm_read with
     the data going RAM->ISA (the 8237 command 00h, as for reads, not the
     compressed timing of the sound path).  NULL when the backend cannot. */
  int (*ddma_arm_write)(void *ctx, unsigned ch, uint32_t off, uint32_t count,
                        uint64_t deadline_us);
  /* Optional: memory on the ISA bus (a VGA card, a PicoMEM, a card BIOS), ISA
     addresses A0000h-FFFFFh.  Bus accesses of `width` bytes (1, 2 or 4) in
     order; addr and n are multiples of it.  NULL when the backend cannot, or
     when the window is not open (it8888ctl mem-open). */
  int (*mem_read)(void *ctx, uint32_t addr, unsigned width, uint8_t *data, uint32_t n);
  int (*mem_write)(void *ctx, uint32_t addr, unsigned width, const uint8_t *data, uint32_t n);
  /* Optional (2026-12-26): asked after a call that took too long.  0 = the
     driver, which times each access on its own, has seen no slow one since the
     backend was opened: the operating system paused this program, not the card.
     1 = it has, or it cannot tell.  NULL = 1.  No bus cycle. */
  int (*was_slow)(void *ctx);
  /* Optional: 1 = another card on this ISA8888 has the DMA for long
     (isa8888_pair): a GUS upload goes by port writes this time. */
  int (*dma_busy)(void *ctx);
  /* Optional (2026-12-27), for the SB session ring next to a card that needs
     the DMA now and then (a floppy controller).  dma_wanted: 1 = it waits.  The
     bridge pauses the Sound Blaster (D0h), finishes the ring, and arms it again
     and lets the card play on once ring_ready says 1: ddma_arm_ring would have
     the turn now.  The ring is also let go when the card has been idle for two
     seconds.  NULL = the ring stays armed until the end, as before. */
  int (*dma_wanted)(void *ctx);
  int (*ring_ready)(void *ctx);
  /* Optional (cfg.dma16): ddma_arm_ring may be called for 16-bit channel ch,
     with a ring of ring_len bytes at buffer offset 0 (count stays in bytes).
     ch 0 = no more; nothing is armed then.  0 = done, else why in err. */
  int (*dma16_open)(void *ctx, unsigned ch, uint32_t ring_len, char *err, size_t errlen);
} isa8888_backend;

/* The emulator. */
typedef struct isa8888_host {
  void *ctx;
  void (*raise_irq)(void *ctx, unsigned irq);
  void (*lower_irq)(void *ctx, unsigned irq);
  int (*dma_get)(void *ctx, unsigned ch, isa8888_dma_state *st);
  /* Write back cur_addr, cur_count, tc and masked. */
  void (*dma_set)(void *ctx, unsigned ch, const isa8888_dma_state *st);
  void (*mem_read)(void *ctx, uint32_t phys, uint8_t *dst, uint32_t n);
  void (*log)(void *ctx, int level, const char *msg);
  /* Optional (gus_async): run fn(arg) once on another thread, one at a time.
     0 = started.  fn calls the backend and may call log.  job_done: 1 once fn
     has returned; with wait, returns only then. */
  int (*job_start)(void *ctx, void (*fn)(void *arg), void *arg);
  int (*job_done)(void *ctx, int wait);
  /* Optional: the guest's own time in us.  With it, a game reads the joystick
     (port 201h) as the bridge measured it: a game counts loops to measure a
     stick, and the emulator runs in bursts, so on the real port the count
     would depend on when the emulator rests. */
  uint64_t (*guest_us)(void *ctx);
} isa8888_host;

typedef struct isa8888_stats {
  uint64_t port_reads, port_writes;
  uint32_t ddma_arms, ddma_finishes;
  uint32_t ddma_timeouts;  /* armed uploads that ended without TC */
  uint32_t ddma_fallbacks; /* switches from DDMA to PIO uploads after a failure */
  uint32_t gus_skips;      /* GUS DMA requests not run (limit, bad 8237 state, ...): guest gets TC without data */
  uint32_t irqs_raised;    /* IRQs raised to the guest (polled card status and bridge latches) */
  uint32_t irq_polls;      /* GUS: extra status polls (gus irq poll us) */
  uint32_t watch_samples;  /* GUS voice watch: positions read */
  uint32_t watch_escapes;  /* GUS voice watch: a rollover voice over 1 KB past its end */
  uint32_t dram_pokes;     /* GUS: guest DRAM pokes (3x7 writes) */
  uint32_t dram_reads;     /* GUS: guest DRAM peeks (3x7 reads) */
  uint32_t dram_reads_known;     /* of those, at bytes the guest had poked or uploaded */
  uint32_t dram_read_mismatches; /* of those, the card gave a different value */
  uint64_t dma_bytes;
  uint32_t pio_uploads;   /* GUS uploads done by PIO */
  uint64_t pio_bytes;     /* bytes the guest uploaded */
  uint64_t pio_written;   /* of those, bytes actually written (changed) */
  uint32_t pio_verify_bad; /* gus pio verify mismatches */
  uint32_t batches;       /* port batches sent */
  uint64_t batch_ops;     /* port writes in them */
  uint64_t batch_us;      /* time in the batch calls */
  uint32_t gus_async_uploads; /* gus_async: uploads the guest ran on during */
  uint32_t gus_async_joins;   /* ... of them the guest waited for in the end */
  uint64_t gus_async_join_us; /* ... and how long */
  uint32_t gus_async_queued;  /* guest port writes held back until an upload's end */
  uint32_t gus_deferred;      /* uploads that waited for another card's transfer while the guest ran on */
  uint64_t gus_deferred_us;   /* ... how long */
  uint32_t gus_deferred_max_us;
  uint32_t pio_sliced;        /* gus_pio_slice_us: uploads that went out in slices */
  uint32_t gus_deferred_joins; /* ... of them the guest waited for in the end */
  uint32_t gap_waits;     /* gus reg write gap: waits */
  uint64_t gap_us;        /* and microseconds waited */
  uint64_t io_us_total;  /* wall time spent in backend port reads/writes */
  uint32_t io_us_max;    /* slowest single port access */
  uint32_t sb_ring_arms;  /* SB session rings armed (sb ring) */
  uint32_t sb_ring_writes; /* host ring writes (guest data / silence fed ahead of the card) */
  uint32_t sb_late_arms;  /* session ring armed at a start command (no 40h before it) */
  uint32_t sb_irq_card;   /* guest IRQs from the card's block IRQ (mixer 82h) */
  uint32_t sb_irq_timed;  /* guest IRQs from time (no card IRQ seen in time) */
  uint32_t sb_mixer_polls; /* mixer 82h reads by the bridge */
  uint32_t sb_mixer_ff;    /* ... that gave FFh */
  uint32_t sb_self_acks;   /* sb_self_ack: card IRQs the bridge acknowledged */
  uint32_t sb_guest_acks_local; /* sb_self_ack: game 2xEh reads answered without the card */
  /* Card writes while the card is in a DMA transfer (2026-12-13: a mixer
     index write during DMA wedged the bus in the 23:33 irqtime run). */
  uint32_t sb_bridge_writes_dma; /* by the bridge on its own: must be 0 */
  uint32_t sb_guest_writes_dma;  /* the game's own (forwarded), incl. its mixer index put back for it */
  uint32_t sb_exit_writes_dma;   /* the bridge's stop at exit (DAh, or a DSP reset) */
  uint32_t sb_opl_writes, sb_opl_reads;   /* guest AdLib port 388h-38Bh accesses sent to the card */
  uint32_t sb_opl_writes_dma;             /* ... of the writes, while the card was in a transfer */
  uint32_t sb_opl_reads_local;            /* reads of 389h/38Bh answered by the bridge (FFh, no card access) */
  uint32_t sb_opl_status_local;
  uint32_t sb_opl_sel_skipped;            /* guest selects not sent (the card had that register selected, or no data followed) */
  uint32_t sb_opl_data_skipped;           /* guest data writes not sent (the register already held the value) */
  uint32_t sb_opl_card_writes;            /* OPL writes that reached the card (select + data) */
  uint32_t sb_opl_bank2;                  /* guest writes to 38Ah/38Bh (OPL3 bank 2) */
  uint32_t sb_opl_keyons;                 /* guest key-on writes (B0-B8 bank 1, bit 5 set) */
  uint32_t sb_opl_keyons_silent;          /* ... with the channel's carrier level 3Fh (the quietest) */
  uint32_t sb_opl_keyon_tl_sum;           /* sum of the carrier levels at key on (0 loudest, 63 quietest) */
  uint32_t sb_opl_reg105;                 /* last guest value of 105h (OPL3 enable) + 1; 0: never written */
  uint32_t sb_opl_status_first;           /* the first 388h status the card answered + 1; 0: none */
  uint32_t sb_protect_reads;              /* reads of base+0 made right after a card write (read after write) */
  uint32_t sb_protect_reads_dma;          /* ... of them, while the card was in a transfer */
  uint32_t sb_writes_dma_all;             /* every card write while the card was in a transfer */
  uint32_t sb_ww_dma;                     /* card writes while in a transfer that came right after another card
                                             write with no read between (must be 0 with read after write on) */           /* 388h status reads answered by the bridge (06h, both timers off) */
  uint32_t sb_irq_late;     /* card IRQs first seen more than the poll window after the clock's block end */
  int32_t sb_irq_err_min, sb_irq_err_max; /* clock estimate minus the block end, bytes, at each card IRQ */
  int32_t sb_irq_fresh_min, sb_irq_fresh_max; /* the same, only card IRQs seen fresh (polled every tick since the last anchor): the clock's real error */
  uint32_t sb_irq_merged;   /* card block ends found merged into one mixer IRQ (emulator stall) */
  uint32_t sb_mixer_skipped;     /* mixer polls not made: the card's index was not 82h during DMA */
  uint32_t sb_mix_restores;      /* sb_mixer_restore: index 82h written back during a transfer */
  int32_t sb_clock_model_ppm;    /* sb_clock_steer: the firmware rate against the nominal, last transfer */
  int32_t sb_clock_steer_ppm;    /* sb_clock_steer: the steering found from card IRQs (against the model) */
  uint32_t sb_clock_steer_updates; /* steering updates (fresh IRQ pairs at least 1 s apart) */
  uint32_t sb_mix_0e_restored;   /* sb_mixer_0e_restore: 0Eh put back to mono at exit (0/1) */
  uint32_t sb_ring_rests;        /* dma_wanted: times the ring was let go */
  uint32_t sb_ring_pauses;       /* ... of them, while the card played */
  uint32_t sb_ring_held;         /* start commands that waited for the ring */
  uint32_t sb_ring_away_ms_max;  /* the longest pause while playing */
  uint32_t sb16_w16_starts;      /* SB16 16-bit (Bxh) transfers started on the session ring */
  uint32_t sb16_ch5_starts;      /* dma16: ... of them over the card's own DMA 5 */
  uint32_t sb16_ch_switches;     /* dma16: ring finished and armed on the other channel, or anew after a stop */
  uint32_t sb_irq_merge_held;    /* sb_clock_steer: a block end NOT counted as merged (estimate within a block + late window) */
  uint32_t sb_ring_ddma_late; /* DDMA calls after the session arm other than the exit finish (must stay 0) */
  uint32_t sb_ses_starts;  /* session ring: guest transfers started */
  uint32_t sb_ses_resets;  /* guest DSP resets while the session ring was armed */
  uint32_t sb_rate_changes; /* guest 40h with a time constant different from its previous one */
  uint32_t sb_irq_clock; /* sb_hold: block ends counted by the clock, the card's IRQ cleared by a late acknowledge */
  uint32_t sb_irq_again; /* sb_hold: IRQs raised again, the guest had lost one */
  uint32_t sb_irq_shown; /* mixer 82h read by the guest for a raised IRQ whose bit the card no longer had */
  uint32_t sb_hold_full; /* ... blocks at which the lag did not cover it: the guest may miss one */
  uint32_t sb_late_looks, sb_hold_max; /* sb_hold: guest looks that came more than a block late; most bytes held back */
  uint32_t sb_ses_sc_loop;  /* single-cycle transfers longer than the guest's auto-init 8237 buffer
                               (the 8237 loops a small buffer; the program follows its position) */
  uint32_t sb_ses_masked_start; /* transfers started while the guest's channel was masked */
  uint32_t sb_dsp_cmd_n[256]; /* guest DSP commands by first byte (arguments not counted) */
  uint32_t host_pauses;       /* accesses that took slow_stop_us or longer while the driver saw a fast one: */
  uint32_t host_pause_max_us; /* ... the operating system paused the emulator, no stop (be.was_slow) */
  uint32_t slow_stops;    /* slow card access: bridge stopped with no reset and no finish */
  uint32_t sb_holds;      /* card's channel kept live on silence (guest masked) */
  uint32_t sb_card_stops; /* bridge's own DSP reset before a finish (exit, slow stop) */
  uint32_t sb_guard_reads;  /* rule 6: reads of base+0Ch between a card write and a DDMA call */
  uint32_t sb_guard_blocks; /* rule 6: guard read failed or slow: DDMA calls stopped */
  uint64_t sb_guard_wait_us; /* rule 6: off-bus waits after the guard reads */
  uint32_t gus_guard_reads;  /* GUS rule 6 (gus_rule6_read): reads of base+6 before a DDMA arm or at exit */
  uint32_t joy_samples;      /* joystick: times the bridge measured the sticks */
  uint32_t joy_reused;       /* joystick: game measurements answered from one a few ms old */
  uint32_t joy_max_us;       /* joystick: longest measurement */
  uint64_t joy_us;           /* joystick: time in them */
  uint32_t midi_irqs;        /* MIDI port: interrupts raised to the guest */
  uint32_t midi_looks;       /* MIDI port: status reads by the bridge for them */
  /* NE2000 (card = ne2k) */
  uint64_t ne_word_reads, ne_word_writes; /* 16-bit data port accesses sent as one 16-bit cycle */
  uint32_t ne_isr_polls;     /* ISR reads by the bridge (tick polls and after a guest IMR/ISR write) */
  uint32_t ne_poll_skips;    /* tick polls not made: the guest had the 8390 on page 1-3 */
  uint32_t ne_resets;        /* guest accesses to the reset port (base+18h-1Fh) */
} isa8888_stats;

typedef struct isa8888_bridge isa8888_bridge;

/* Fill a config with defaults for a card profile (no ranges). */
void isa8888_config_defaults(isa8888_config *cfg, int card);
/* Add guest ports [first,last] mapped to host ports starting at host_first. */
int isa8888_config_add_range(isa8888_config *cfg, uint16_t first, uint16_t last,
                             uint16_t host_first);
/* Parse "220-22f,388-38b:8788,1d0" (hex) and add each range.  A range is
   placed at guest+alias, or at an explicit real port given after ':' (the
   first guest port of the range maps to it).  Real ports 8380-83FF are the
   IT8888's own DDMA registers; isa8888_create refuses any range that lands
   there. */
int isa8888_config_parse_ports(isa8888_config *cfg, const char *spec,
                               uint16_t alias);

isa8888_bridge *isa8888_create(const isa8888_config *cfg,
                               const isa8888_backend *be,
                               const isa8888_host *host);
void isa8888_destroy(isa8888_bridge *br);

/* Does the bridge own this guest port? */
int isa8888_owns_port(const isa8888_bridge *br, uint16_t port);

uint8_t isa8888_io_read(isa8888_bridge *br, uint16_t port);
void isa8888_io_write(isa8888_bridge *br, uint16_t port, uint8_t val);
/* 16-bit guest access (low byte at port, high at port+1).  NE2000: the data
   port (base+10h-17h) goes to the card as ONE 16-bit cycle when the backend
   has port_read16/port_write16 (the card is in word mode, DCR WTS=1, and a
   byte cycle there would move the remote DMA by one byte); everything else
   is two byte accesses, low port first, as DOSBox-X splits them. */
uint16_t isa8888_io_read16(isa8888_bridge *br, uint16_t port);
void isa8888_io_write16(isa8888_bridge *br, uint16_t port, uint16_t val);

/* One 16-bit cycle at `port` whatever the card is, for a driver in the
   emulator that knows its port is 16 bits wide (a SCSI chip's buffer).
   1 = done, 0 = not possible (an odd port, one that `ports` does not have, or
   a backend without port_read16/port_write16): then nothing was accessed. */
int isa8888_port_read16(isa8888_bridge *br, uint16_t port, uint16_t *val);
int isa8888_port_write16(isa8888_bridge *br, uint16_t port, uint16_t val);
/* The same for one 32-bit write to a port that is a multiple of 4. The IT8888
   makes four byte cycles of it on an 8-bit card, lowest port first. */
int isa8888_port_write32(isa8888_bridge *br, uint16_t port, uint32_t val);
/* n (up to ISA8888_POST_MAX) such 16-bit and 32-bit writes in order, in one
   driver call.  0 = not possible (also: a backend without port_batch). */
#define ISA8888_POST_MAX 256u
int isa8888_port_write_batch(isa8888_bridge *br, const isa8888_port_op *ops, unsigned n);

/* Emulated 8237 mask bit of the configured channel changed. */
void isa8888_dma_mask_event(isa8888_bridge *br, unsigned ch, int masked);

/* Call about once per emulated millisecond. */
void isa8888_tick(isa8888_bridge *br);
/* midi_irq: call it every 0.1 ms or so of guest time after the guest wrote to
   330h, until it returns 0.  The port takes a moment to ask for the next event,
   and events of one chord come one by one: at one look a tick a chord would
   come apart.  1 = nothing yet, look again. */
int isa8888_midi_poll(isa8888_bridge *br);
/* GUS: one extra card IRQ status poll (call it between ticks for a faster
   wave IRQ; the host decides how often). */
void isa8888_poll_irq(isa8888_bridge *br);
/* GUS and NE2000 with the card's real interrupt (isa8888_irqwire.h).  on: the
   ticks do not read the card's status any more, except while the guest's IRQ
   is up; the host calls isa8888_irq_look when the interrupt fires.  A look is
   one status read, and raises or lowers the guest's IRQ to match.  0 = the
   card does not ask, 1 = it does, 2 = it cannot be read now (an upload runs, or
   the NE2000 is not on page 0): look again soon.  3 = it does, but its
   interrupt is switched off on the card.  on = 2: the host never looks while
   the guest's handler runs, so what is still pending afterwards is new. */
void isa8888_set_irq_line(isa8888_bridge *br, int on);
int isa8888_irq_look(isa8888_bridge *br);

/* Stop everything now (emulator reset, pause or exit). */
void isa8888_quiesce(isa8888_bridge *br);

/* 1 once the IT8888 stopped answering; all I/O is refused from then on. */
int isa8888_is_dead(const isa8888_bridge *br);
/* NE2000: 1 = the card runs in an 8-bit slot (see ne_bus). */
int isa8888_ne_8bit(const isa8888_bridge *br);
/* The guest reads its 8237's position on the Sound Blaster's channel (sb_hold). */
void isa8888_sb_guest_looks(isa8888_bridge *br);
/* sb ring: bytes the card runs behind the guest's 8237 view in the current
   auto-init transfer (cfg.sb_lag_us); 0 otherwise. */
uint32_t isa8888_sb_ring_lag(const isa8888_bridge *br);
/* The guest's DMA channel of the running (or last) transfer: cfg.dma, or cfg.dma16. */
unsigned isa8888_sb_guest_dma(const isa8888_bridge *br);
/* backend=sim with cfg.sb_tap: byte j of the current transfer as the guest's
   emulated 8237 delivered it (read from guest memory when the 8237 view moved
   past it); -1 if j is not recorded (not reached yet, older than 64 KB); -2 if
   there is no tap (no session ring transfer, or cfg.sb_tap off).
   *view = transfer bytes the guest's 8237 view has passed. */
int isa8888_sb_ring_tap(const isa8888_bridge *br, uint64_t j, uint64_t *view);
/* The same, looked up by where the card took its byte k of the transfer (k
   counting the lag's silence): ring slot `slot` (0..ring length-1) holds the
   bridge's transfer byte j; *off = j + lag - k (the card's own offset against the bridge's clock: a constant
   latency, not wrong data; a stale lap shows as a byte that differs). */
int isa8888_sb_ring_tap_slot(const isa8888_bridge *br, uint64_t k, uint32_t slot, int64_t *off, uint64_t *view);
/* The bridge's transfer count (starts so far): tells transfers apart. */
uint32_t isa8888_sb_ring_xfer_id(const isa8888_bridge *br);
/* sb ring debugging: the session state as text. */
void isa8888_sb_ring_debug(isa8888_bridge *br, char *buf, unsigned n);
/* Waits for a GUS upload that still runs (gus_async); call it before reading
   the stats of a bridge that is about to go. */
void isa8888_finish_upload(isa8888_bridge *br);
void isa8888_get_stats(const isa8888_bridge *br, isa8888_stats *out);
/* 1 while GUS uploads go by DDMA (0 after a refusal at start or a fallback). */
int isa8888_gus_uploads_ddma(const isa8888_bridge *br);

#ifdef __cplusplus
}
#endif
#endif

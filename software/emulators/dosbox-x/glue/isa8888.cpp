/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * DOSBox-X glue for the ISA8888 bridge: real ISA card passthrough.
 *
 * Guest port I/O in the configured ranges goes to the real card through the
 * it8888vdma driver; guest 8237 DMA on the card's channel is carried by an
 * IT8888 DDMA transfer; the card's IRQ is raised on the emulated PIC.
 * All of the logic is in isa8888_bridge.c; this file only adapts it to
 * DOSBox-X (config section, I/O handlers, DmaChannel, PIC, 1 ms tick).
 *
 * card = fdc (a real floppy drive as A:) is in isa8888_fdc.cpp.  With
 * floppy = true it runs next to the card here, on a second ISA8888: each has
 * its own backend (driver handle, port block, DMA channel), nothing is shared.
 *
 * Files: isa8888.cpp isa8888_bridge.[ch] isa8888_backend_win32.[ch]
 *        isa8888_backend_sim.[ch] (backend=sim: a simulated card, no driver)
 *        it8888_public.h   (all in src/hardware/)
 */
#include <stdio.h>
#include <stdlib.h> /* atexit */
#include <string.h>
#include <string>
#ifdef _WIN32
#include <io.h> /* _commit */
#endif
#include <algorithm>
#include <atomic>
#include <chrono> /* steady_clock = QueryPerformanceCounter on Windows */
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "dosbox.h"
#include "cpu.h"
#include "inout.h"
#include "logging.h"
#include "mem.h"
#include "paging.h"
#include "pic.h"
#include "regs.h"
#include "cpu.h"
#include "callback.h"
#include "dma.h"
#include "timer.h"
#include "setup.h"
#include "control.h"

#include "isa8888_bridge.h"
#include "isa8888_backend_win32.h"
#include "isa8888_backend_sim.h"
#include "isa8888_vga_sim.h"
#include "isa8888_picomem_sim.h"
#include "isa8888core/include/isa8888/it8888_cfg.h" /* window words: core hw/it8888_cfg.c */
#include "isa8888core/backends/sim/isa8888_fdc_sim.h"
#include "isa8888core/cards/isa8888_share.h" /* the floppy on this card's ISA8888 */
#include "isa8888core/cards/isa8888_pair.h" /* gus = true: two sound cards */
#include "isa8888core/backends/sim/isa8888_pair_sim.h"
#include "isa8888core/cards/isa8888_irqline.h" /* hardware irq = true: when the line may come on again */
#include "isa8888core/cards/isa8888_irqwire.h" /* the same for card = gus and what is next to it: which card asked */

void Null_Init(Section *sec);

/* Writes for the card that go on while the guest does: a thread of its own
 * sends them, in order.  Reads wait until it is done (drain).
 *
 * The guest can also put a wait in between: for one of some bits of a status
 * port, before what comes after it is written.  When a bad bit is set by then,
 * or it takes 3 s, all writes up to the next drain are dropped: the card does
 * not want them.  state() tells the guest without waiting. */
class isa8888_ahead {
public:
    enum { SIZE = 32768, MOST = 256 /* to one driver call */, WAIT = 255 /* a width */ };
    struct calls {
        void (*wide)(void *, const isa8888_port_op *, unsigned n); /* 16-bit and 32-bit writes */
        void (*byte)(void *, unsigned port, unsigned value);
        unsigned (*look)(void *, unsigned port);
        void (*begin)(void *); /* the thread's first call, or NULL */
        void *ctx;
    };
    unsigned long long dropped = 0;

    bool start(const calls &with) {
        c = with;
        try { t = std::thread(&isa8888_ahead::run, this); } catch (...) { return false; }
        id = t.get_id();
        return true;
    }
    void stop(void) {
        if (!t.joinable()) return;
        drain();
        quit.store(true);
        { std::lock_guard<std::mutex> l(m); }
        cv.notify_all();
        t.join();
    }
    bool running(void) const { return t.joinable(); }
    bool here(void) const { return std::this_thread::get_id() == id; }
    bool busy(void) const { return tail.load(std::memory_order_acquire) != head.load(std::memory_order_relaxed); }

    /* the emulator's thread only */
    void put(unsigned port, unsigned width, uint32_t value) {
        const uint32_t h = head.load(std::memory_order_relaxed);
        while (h - tail.load(std::memory_order_acquire) >= SIZE) std::this_thread::yield();
        isa8888_port_op &o = ring[h % SIZE];
        o.port = (uint16_t)port;
        o.width = (uint8_t)width;
        o.reserved = 0;
        o.value = value;
        head.store(h + 1u, std::memory_order_seq_cst);
        if (asleep.load(std::memory_order_seq_cst)) {
            { std::lock_guard<std::mutex> l(m); }
            cv.notify_all();
        }
    }
    /* one of these bits of that port, and none of the bad ones */
    void wait_for(unsigned port, unsigned bits, unsigned bad) { put(port, WAIT, bits | bad << 8); }
    /* writes that wait in line; bit 31: they are being dropped */
    uint32_t state(void) const {
        return (head.load(std::memory_order_relaxed) - tail.load(std::memory_order_acquire)) | (drop.load() ? 0x80000000u : 0u);
    }
    uint32_t written(void) const { return head.load(std::memory_order_relaxed); }
    void drain(void) {
        if (!t.joinable()) return;
        for (unsigned i = 0; busy(); i++)
            if (i > 2000u) std::this_thread::yield();
        drop = false; /* the thread has nothing to do now */
    }

private:
    typedef std::chrono::steady_clock clock;
    calls c;
    isa8888_port_op ring[SIZE];
    std::atomic<uint32_t> head{0}, tail{0};
    std::atomic<bool> asleep{false}, quit{false};
    std::atomic<bool> drop{false};
    std::mutex m;
    std::condition_variable cv;
    std::thread t;
    std::thread::id id;

    bool anything(uint32_t at) const { return head.load(std::memory_order_seq_cst) != at; }
    void run(void) {
        if (c.begin) c.begin(c.ctx);
        uint32_t at = 0;
        for (;;) {
            if (!anything(at)) {
                const clock::time_point from = clock::now();
                while (!anything(at) && !quit.load() && clock::now() - from < std::chrono::microseconds(500)) std::this_thread::yield();
                if (!anything(at)) {
                    std::unique_lock<std::mutex> l(m);
                    asleep.store(true, std::memory_order_seq_cst);
                    cv.wait(l, [this, at] { return anything(at) || quit.load(); });
                    asleep.store(false, std::memory_order_seq_cst);
                }
                if (!anything(at)) return; /* quit */
            }
            const uint32_t end = head.load(std::memory_order_acquire);
            const isa8888_port_op *o = &ring[at % SIZE];
            uint32_t n = 1;
            if (o->width == WAIT) {
                if (!drop) hold(o->port, o->value & 255u, o->value >> 8);
            } else if (o->width == 1) {
                if (drop) ++dropped; else c.byte(c.ctx, o->port, o->value);
            } else {
                while (n < MOST && at + n != end && (at + n) % SIZE && (o[n].width == 2 || o[n].width == 4)) n++;
                if (drop) dropped += n; else c.wide(c.ctx, o, n);
            }
            at += n;
            tail.store(at, std::memory_order_release);
        }
    }
    void hold(unsigned port, unsigned bits, unsigned bad) {
        const clock::time_point from = clock::now();
        unsigned v;
        while (!((v = c.look(c.ctx, port)) & bits))
            if (clock::now() - from > std::chrono::seconds(3)) break;
        if (!(v & bits) || (v & bad)) drop = true;
    }
};

/* isa8888_fdc.cpp: card = fdc, a real floppy drive as A: */
void ISA8888_FDC_Start(Section_prop *section, const char *slot, const isa8888_backend *side = NULL, unsigned side_base = 0);
unsigned ISA8888_FDC_Window(Section_prop *section, const isa8888_backend *be, std::string &why);
void ISA8888_FDC_Refuse(const char *why);
bool ISA8888_WindowOpen(const isa8888_backend *be, unsigned port, unsigned len, std::string *values);
void ISA8888_FDC_Stop(void);
void ISA8888_FDC_ShellReady(Section *);
void ISA8888_FDC_AddConfig(Section_prop *secprop);
/* isa8888_picogfx.cpp: what DOSBox-X shows, on the card's own monitor */
bool isa8888_picogfx_start(const isa8888_backend *be, uint16_t base, bool dry, const char *file, const char *tries);
void isa8888_picogfx_stop(void);
/* isa8888_scsi.cpp: the disk on a SCSI card, a drive letter with ISASCSI.COM */
void ISA8888_SCSI_Stop(void);
void ISA8888_SCSI_AddConfig(Section_prop *secprop);

/* one ISA8888 for more than one card: whose turn it is on the bus */
struct isa_share_mutex {
    std::mutex m;
    std::atomic<int> wanted{0};
};

static struct {
    isa8888_bridge *br = NULL;
    isa8888_backend be;       /* the driver; with share, the bridge gets its side of it instead */
    isa8888_share *share = NULL; /* card = gus and the floppy on one ISA8888 */
    isa_share_mutex *share_mx = NULL;
    unsigned share_ticks = 0;
    isa8888_config cfg;
    bool backend_open = false;
    bool sim = false;         /* backend=sim: simulated card, the driver is never opened */
    std::string sim_wav_p, sim_wav_i;
    bool dma_hooked = false;
    bool tick_added = false;
    int irq_poll_us = 0;      /* gus irq poll us (0 = off) */
    bool dead_reported = false;
    FILE *trace = NULL;
    double trace_t0 = 0.0;
    bool trace_io = false;    /* "trace io": every guest access and tick to the trace, on disk before the access */
    IO_ReadHandleObject rd[ISA8888_MAX_RANGES];
    IO_WriteHandleObject wr[ISA8888_MAX_RANGES];
    IO_WriteHandleObject wide; /* wide ports: 16-bit and 32-bit writes */
    Bitu wide_last = 0;
    isa8888_port_op post[ISA8888_POST_MAX]; /* wide writes that wait for the next flush */
    unsigned post_n = 0;
    unsigned long long posts = 0, post_calls = 0;
    IO_ReadHandleObject ahead_rd[2]; /* the program asks for it with a 16-bit read; the line's state with a 32-bit one */
    isa8888_ahead *ahead = NULL;     /* on the heap: a thread that still runs at exit() must not lose it */
    bool ahead_on = false;
    uint32_t ahead_asked = 0;          /* what had been put in line when the guest last asked */
    std::mutex ahead_mx;             /* what the bridge says on that thread */
    std::vector<std::pair<int, std::string> > ahead_log;
    /* sim position metric (sim_oracle) */
    uint64_t pe_n, pe_64, pe_128, pe_256, pe_burst; int64_t pe_sum, pe_min, pe_max;
    uint64_t tap_used, tap_miss; /* oracle bytes from the bridge's 8237 tap; card bytes not yet passed by the guest's 8237 view */
    /* the card's ring offset against the bridge's clock (tap by ring slot) */
    int64_t off_min, off_max, off_t_min, off_t_max; uint64_t off_n, off_xfers, off_moved; int64_t off_moved_max; bool off_in; uint64_t off_unused_;
    uint32_t off_id, off_logged; uint64_t off_k0, off_kn; int64_t off_first, off_last, off_prev; uint64_t off_same;
    /* sim stall injection: the emulator stops in the tick handler, outside
       any card access, while the simulated card plays on */
    uint32_t stall_ms, stall_every_ms, stalls; double stall_last;
} isa;

/* net = true: an NE2000 on the PicoGUS's ISA8888, next to it and the floppy.
   A bridge of its own on the share's third view; driven by the emulator's
   thread only. */
static struct {
    isa8888_bridge *br = NULL;
    isa8888_config cfg;
    int irq_poll_us = 0;
    IO_ReadHandleObject rd;
    IO_WriteHandleObject wr;
} isanet;

/* gus = true (card = sb): a Gravis Ultrasound or a PicoGUS in GUS mode next to
   the Sound Blaster on one ISA8888 (core isa8888_pair).  A bridge of its own;
   driven by the emulator's thread only. */
static struct {
    isa8888_bridge *br = NULL;
    isa8888_pair *pair = NULL;
    isa8888_backend be;
    isa8888_config cfg;
    int irq_poll_us = 0;
    bool dma_hooked = false;
    bool sim = false;
    /* the program's loops on register 8Dh (is the volume ramp over?), for the exit report */
    uint8_t reg = 0;
    bool in_loop = false;
    uint64_t loop_t0 = 0;
    uint32_t ramp_polls = 0, ramp_loops = 0, ramp_max_us = 0;
    uint64_t charged_us = 0;  /* time of slow accesses passed in DOS */
    isa8888_pair_sim simc;
    IO_ReadHandleObject rd[ISA8888_MAX_RANGES];
    IO_WriteHandleObject wr[ISA8888_MAX_RANGES];
} isagus;

/* gfx ports (card = gus): a PicoGFX on the PicoGUS's ISA8888, next to it.  For
   screen = picogfx, or for programs that use it themselves: then it has a bridge
   of its own, which wide ports and its thread (isa8888_ahead) use. */
static struct {
    isa8888_bridge *br = NULL;
    isa8888_backend be;       /* the share's view for it */
    isa8888_config cfg;
    IO_ReadHandleObject rd;
    IO_WriteHandleObject wr;
} isagfx;
/* the card of wide ports */
static isa8888_bridge *wide_br(void) { return isagfx.br ? isagfx.br : isa.br; }

/* memory = d0000-d3fff: the card's memory, in the guest at the same address.
   One bus access per guest access; the emulator's thread only. */
static struct {
    isa8888_backend be;       /* the driver, or the share's third view */
    std::vector<uint8_t> pages; /* 4 KB pages that are the card's */
    unsigned long long reads = 0, writes = 0, failed = 0;
    bool on = false;
} isamem;

/* The card BIOSes in the memory= pages, read once at start and run from this
   copy, as a PC does with shadow RAM: every byte of code would be a driver call
   otherwise.  Only whole pages of a BIOS with a good checksum.  Writes still go
   to the card. */
static struct {
    uint32_t base = 0xC8000u;
    std::vector<uint8_t> data; /* C8000-EFFFF */
    bool page[256] = {};
} isarom;

/* card = picomem: its RAM pages, see isa8888_ram_rd */
static struct {
    uint8_t rbuf[1024], wbuf[1024];
    uint32_t ra = 0, rn = 0;   /* read ahead */
    uint32_t next = 0;         /* where the last read ended */
    uint32_t ahead = 4;
    uint32_t wa = 0, wn = 0;   /* writes not sent yet */
    unsigned ww = 1;
    unsigned long long calls = 0;
} isaram;

/* card = picomem.  The IT8888 does not pass a card's interrupt on, but the
   PicoMEM also sets a byte in its shared memory when it raises one (PM_IRR),
   and its BIOS clears it.  Read once per emulated ms. */
static struct {
    bool on = false;
    uint32_t irr = 0, vars = 0;   /* linear addresses, 0 = not found */
    int irq = -1;                 /* for the BIOS's search at start */
    bool test = false;            /* that search is running */
    int up = -1;                  /* the line that is up in the guest */
    unsigned raised = 0;
    bool legacy = false;          /* its boot code runs, and will hand over to DOSBox-X's own DOS */
} isapm;
static bool isa_boot_card = false;
enum { PM_CONF_BOOT = 82 + 208 }; /* in its shared memory: the "PicoMEM boot" setting */

/* card = vga: the guest's video is the real card.  DOSBox-X runs as a CGA PC,
   whose BIOS has no video ROM of its own.  Its search for adapter ROMs finds
   the card's BIOS at C0000 and runs it, as on a real PC.  The first read there
   hands ports 3B0-3DF and A0000-BFFFF to the card.
   A card with no BIOS (CGA, Hercules, MDA, Tandy) is driven by DOSBox-X's own
   BIOS, as by a PC's: it has the ports and the memory from the start, and
   machine= says which type the guest sees. */
static struct {
    isa8888_backend be;       /* the driver, or a view of the share (video = true) */
    std::vector<uint8_t> rom; /* the card's BIOS, read once: served from here, like shadow RAM */
    bool armed = false, on = false;
    bool live = false;        /* C0000-C7FFF is read from the card each time: its type may change while DOSBox-X runs */
    bool no_bios = false;
    /* writes to A0000-BFFFF at rising addresses go to the driver in one call */
    uint8_t wbuf[1024];
    uint32_t wa = 0, wn = 0;
    unsigned ww = 0;
    unsigned long long calls = 0;
    unsigned retaken = 0;     /* times DOSBox-X's own video took A0000-BFFFF back */
} isavga;

/* video = true: a video card on the PicoGUS's ISA8888, next to it.  Its ports
   have a bridge of their own on a view of the share, as the network card's;
   the rest is isavga. */
static struct {
    isa8888_bridge *br = NULL;
    isa8888_config cfg;
    IO_ReadHandleObject rd[ISA8888_MAX_RANGES];
    IO_WriteHandleObject wr[ISA8888_MAX_RANGES];
} isavid;

/* backend = sim with card = gus: a simulated PicoGUS and floppy controller
   (isa8888_fdc_sim), and with video = true a simulated video card. */
static struct {
    bool on = false;
    isa8888_backend cards, video; /* video.ctx NULL = none */
    unsigned long long video_ports = 0, video_mem = 0;
} isasim;
static void isa8888_ram_flush(void);
static void isa8888_vga_flush(void);
static void isa8888_wide_flush(void);

/* ---- emulator side of the bridge ---- */

static void trace_line(const char *msg, bool commit);
static bool trace_io_on(void);
static void host_raise_irq(void *, unsigned irq) {
    if (trace_io_on()) { char m[40]; sprintf(m, "IRQ %u raised", irq); trace_line(m, false); }
    PIC_ActivateIRQ(irq);
}
static void host_lower_irq(void *, unsigned irq) {
    if (trace_io_on()) { char m[40]; sprintf(m, "IRQ %u lowered", irq); trace_line(m, false); }
    PIC_DeActivateIRQ(irq);
}

static int host_dma_get(void *, unsigned ch, isa8888_dma_state *st) {
    DmaChannel *c = GetDMAChannel((uint8_t)ch);
    if (c == NULL) return -1;
    memset(st, 0, sizeof(*st));
    st->page_base = c->pagebase;
    st->base_addr = c->baseaddr;
    st->cur_addr = (uint16_t)c->curraddr;
    st->base_count = c->basecnt;
    st->cur_count = c->currcnt;
    st->masked = c->masked ? 1 : 0;
    st->autoinit = c->autoinit ? 1 : 0;
    st->decrement = c->increment ? 0 : 1;
    st->dir = c->transfer_mode; /* DMAT_WRITE=1 (to memory), DMAT_READ=2 */
    st->tc = c->tcount ? 1 : 0;
    st->is16 = c->DMA16 ? 1 : 0;
    return 0;
}

static void host_dma_set(void *, unsigned ch, const isa8888_dma_state *st) {
    DmaChannel *c = GetDMAChannel((uint8_t)ch);
    if (c == NULL) return;
    /* Plain field updates: SetMask()/ReachedTC() would call back into us. */
    c->curraddr = st->cur_addr;
    c->currcnt = st->cur_count;
    if (st->tc) c->tcount = true;
    c->masked = st->masked != 0;
}

static void host_mem_read(void *, uint32_t phys, uint8_t *dst, uint32_t n) {
    const uint64_t limit = (uint64_t)MEM_TotalPages() * 4096u;
    if ((uint64_t)phys + n > limit) {
        memset(dst, 0x80, n);
        return;
    }
    memcpy(dst, MemBase + phys, n);
}

/* backend=sim oracle: the byte a real SB + 8237 would fetch as byte k of the
   current transfer, from guest memory as it is now. */
static double wall_ms(void);
static void trace_line(const char *msg, bool commit);
static void sim_off_end(void) {
    if (!isa.off_in) return;
    const int64_t w = isa.off_t_max - isa.off_t_min;
    /* each transfer's offset (2026-12-13, ST3: -56..+64 and "moved 56 within
       a transfer", when transfers were told apart by k going down) */
    /* only transfers whose offset differs from the one before, or that moved
       (the offset changes at a DSP reset or masked start, by the card's ppm
       times the time into the transfer; a plain re-issue keeps it) */
    const bool same = isa.off_xfers > 1u && w == 0 && isa.off_first == isa.off_prev;
    if (same) isa.off_same++;
    isa.off_prev = isa.off_last;
    if (!same && isa.off_logged < 40u) {
        isa.off_logged++;
        LOG_MSG("ISA8888: SIM ring offset, transfer %u: card bytes %llu..%llu compared, offset %+lld at the first, %+lld at the last (%+lld..%+lld)",
                (unsigned)isa.off_id, (unsigned long long)isa.off_k0, (unsigned long long)isa.off_kn,
                (long long)isa.off_first, (long long)isa.off_last, (long long)isa.off_t_min, (long long)isa.off_t_max);
    }
    if (w > 2) isa.off_moved++;
    if (w > isa.off_moved_max) isa.off_moved_max = w;
    isa.off_in = false;
}
static int sim_oracle(void *, uint64_t k, uint32_t slot) {
    if (isa.cfg.dma < 0) return -1;
    DmaChannel *c = GetDMAChannel((uint8_t)(isa.br ? isa8888_sb_guest_dma(isa.br) : (unsigned)isa.cfg.dma));
    if (c == NULL || c->masked) return -1;
    if (c->DMA16 && !isa.cfg.sb_tap) return -1; /* only the tap knows a 16-bit channel's bytes */
    const uint64_t len = ((uint64_t)c->basecnt + 1u) << (c->DMA16 ? 1 : 0), lag = isa.br ? isa8888_sb_ring_lag(isa.br) : 0u;
    if (k < lag) return 0x80; /* the lag's silence */
    k -= lag;
    if (!c->autoinit && k >= len) return -1;
    /* The simulated card catches up in one burst after the emulator was
       stopped (it only advances on a card access): those bytes are compared
       against a guest position already moved on, so they are left out. */
    static double pe_wall = 0.0; static uint64_t pe_k0 = 0;
    const double wnow = wall_ms();
    if (wnow - pe_wall > 0.2) { pe_wall = wnow; pe_k0 = k; }
    const bool burst = k - pe_k0 > 33u;
    if (burst) isa.pe_burst++;
    /* 2026-12-13 (Second Reality, Scream Tracker 3): with the session ring the
       reference is the bridge's 8237 tap: each byte as guest memory held it
       when the guest's emulated 8237 moved past it, which is when a real SB +
       8237 would have fetched it.  Reading guest memory now (below) is wrong
       for a program that mixes into the part of its buffer the 8237 has just
       passed (the next lap) and for a single-cycle transfer that starts in the
       middle of a looping 8237 buffer: 530926 of 570813 bytes "differed". */
    if (isa.br && isa.cfg.sb_tap) {
        uint64_t view = 0;
        int64_t off = 0;
        /* 2026-12-13: by ring slot.  Looked up by k, a card that sits a few
           bytes behind the bridge's clock (ST3: 243, then 79 after the reset
           fix; SR: 1) played the right bytes a little later, and 70 % of
           them "differed".  By slot, the data is compared exactly (a stale
           lap still differs); the offset is reported on its own. */
        const int tb = isa8888_sb_ring_tap_slot(isa.br, k + lag, slot, &off, &view);
        if (tb != -2) {
            const uint32_t id = isa8888_sb_ring_xfer_id(isa.br);
            if (!isa.off_in || id != isa.off_id) { /* a new transfer (the bridge's count, not k going down) */
                sim_off_end();
                isa.off_in = true; isa.off_xfers++;
                isa.off_id = id;
                isa.off_k0 = k;
                isa.off_first = off;
                isa.off_t_min = isa.off_t_max = off;
            }
            isa.off_kn = k;
            isa.off_last = off;
            if (off < isa.off_t_min) isa.off_t_min = off;
            if (off > isa.off_t_max) isa.off_t_max = off;
            if (!isa.off_n || off < isa.off_min) isa.off_min = off;
            if (!isa.off_n || off > isa.off_max) isa.off_max = off;
            isa.off_n++;
        }
        if (tb != -2) {
            if (!burst) {
                const int64_t e = (int64_t)k - (int64_t)view;
                isa.pe_n++;
                isa.pe_sum += e;
                if (e > isa.pe_max) isa.pe_max = e;
                if (e < isa.pe_min) isa.pe_min = e;
                const int64_t a = e < 0 ? -e : e;
                if (a >= 256) isa.pe_256++;
                else if (a >= 128) isa.pe_128++;
                else if (a >= 64) isa.pe_64++;
            }
            if (tb < 0) { isa.tap_miss++; return -1; }
            isa.tap_used++;
            return tb;
        }
    }
    if (c->autoinit && len >= 256u && !burst) {
        /* 2026-12-13: where the guest's 8237 says the transfer is, against the
           card's own byte k.  A game that writes "the block after the one
           playing" writes stale-lap data when this is off by more than its
           lead; the byte oracle below cannot see that (it reads the same
           guest memory the card got). */
        int64_t g = (int64_t)(((uint64_t)c->curraddr - c->baseaddr) % len), cd = (int64_t)(k % len);
        int64_t e = cd - g;
        if (e > (int64_t)len / 2) e -= (int64_t)len;
        if (e < -(int64_t)len / 2) e += (int64_t)len;
        isa.pe_n++;
        isa.pe_sum += e;
        if (isa.pe_n % 11111u == 1u) { /* about once a second: a time series in the trace */
            char m[220];
            uint64_t bk = 0;
            if (isa.br) { isa8888_stats st; isa8888_get_stats(isa.br, &st); bk = st.sb_irq_merged; }
            sprintf(m, "SIM position sample: card byte %llu (offset %lld), guest 8237 offset %lld (cur %05X base %04X count %u of %u), error %+lld, merged so far %llu",
                    (unsigned long long)k, (long long)cd, (long long)g, (unsigned)c->curraddr, (unsigned)c->baseaddr,
                    (unsigned)c->currcnt, (unsigned)c->basecnt, (long long)e, (unsigned long long)bk);
            trace_line(m, false);
        }
        if (e > isa.pe_max) isa.pe_max = e;
        if (e < isa.pe_min) isa.pe_min = e;
        const int64_t a = e < 0 ? -e : e;
        if (a >= 256) isa.pe_256++;
        else if (a >= 128) isa.pe_128++;
        else if (a >= 64) isa.pe_64++;
    }
    const uint64_t phys = (uint64_t)c->pagebase + c->baseaddr + (k % len);
    if (phys >= (uint64_t)MEM_TotalPages() * 4096u) return -1;
    return MemBase[phys];
}

static void sim_mismatch(void *, uint64_t k, uint32_t pos, uint8_t played, int ideal) {
    char d[300], m[420];
    if (isa.br) isa8888_sb_ring_debug(isa.br, d, sizeof(d)); else d[0] = 0;
    sprintf(m, "SIM mismatch: transfer byte %llu at ring %u: played %02X, a real SB %02X; bridge: %s",
            (unsigned long long)k, (unsigned)pos, played, ideal, d);
    LOG_MSG("ISA8888: %s", m);
}

/* Crash-safe trace: every bridge message, including the step-by-step DMA
   debug lines, committed to disk before the bridge goes on to the hardware
   access it describes.  After a hard freeze the last line says where it was. */
static double wall_ms(void) {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

static void trace_line(const char *msg, bool commit = true) {
    if (!isa.trace) return;
    /* real ms since the bridge started, then emulated ms */
    fprintf(isa.trace, "%11.3f [emu %10.3f] %s\n", wall_ms() - isa.trace_t0,
            (double)PIC_FullIndex(), msg);
    fflush(isa.trace);
#ifdef _WIN32
    if (commit) _commit(_fileno(isa.trace));
#endif
}

/* ---- the upload thread (gus upload background) ----
   One job at a time: the bridge's wait for a GUS upload.  While `fn` is set,
   the job alone uses the bridge's card access. */
struct isa_worker {
    std::mutex m;
    std::condition_variable cv;     /* any change of fn or quit */
    void (*fn)(void *) = NULL;
    void *arg = NULL;
    bool quit = false;
    std::vector<std::pair<int, std::string> > log; /* DOSBox-X's log and the trace are for the emulator's thread only */
    std::thread t;
};
/* On the heap: a thread that still runs at exit() must not lose its mutex. */
static isa_worker *upl = NULL;

static void host_log(void *, int level, const char *msg);

static void upl_main(isa_worker *w) {
    if (!isa.sim) isa8888_win32_thread_high(); /* the finish must follow the card's TC at once */
    std::unique_lock<std::mutex> l(w->m);
    for (;;) {
        w->cv.wait(l, [w] { return w->fn != NULL || w->quit; });
        if (w->fn == NULL) return;
        void (*fn)(void *) = w->fn;
        void *arg = w->arg;
        l.unlock();
        fn(arg);
        l.lock();
        w->fn = NULL;
        w->cv.notify_all();
    }
}

static int host_job_start(void *, void (*fn)(void *), void *arg) {
    if (upl == NULL) return -1;
    {
        std::lock_guard<std::mutex> l(upl->m);
        upl->arg = arg;
        upl->fn = fn;
    }
    upl->cv.notify_all();
    return 0;
}

static int host_job_done(void *, int wait) {
    std::vector<std::pair<int, std::string> > lines;
    {
        std::unique_lock<std::mutex> l(upl->m);
        if (wait) upl->cv.wait(l, [] { return upl->fn == NULL; });
        if (upl->fn != NULL) return 0;
        lines.swap(upl->log);
    }
    for (const std::pair<int, std::string> &s : lines) host_log(NULL, s.first, s.second.c_str());
    return 1;
}

static void upl_start(void) {
    upl = new isa_worker;
    try {
        std::lock_guard<std::mutex> l(upl->m); /* upl->t is set before a job can log */
        upl->t = std::thread(upl_main, upl);
    } catch (...) {
        delete upl;
        upl = NULL;
        LOG_MSG("ISA8888: no thread for GUS uploads: DOSBox-X waits for each one");
    }
}

static void upl_stop(void) {
    if (upl == NULL) return;
    {
        std::lock_guard<std::mutex> l(upl->m);
        upl->quit = true;
    }
    upl->cv.notify_all();
    upl->t.join();
    delete upl;
    upl = NULL;
}

static void host_log(void *, int level, const char *msg) {
    if (isa.ahead && isa.ahead->here()) {
        std::lock_guard<std::mutex> l(isa.ahead_mx);
        isa.ahead_log.push_back(std::make_pair(level, std::string(msg)));
        return;
    }
    if (upl && std::this_thread::get_id() == upl->t.get_id()) {
        std::lock_guard<std::mutex> l(upl->m);
        upl->log.push_back(std::make_pair(level, std::string(msg)));
        return;
    }
    /* Per-upload numbers come thousands of times a run and carry no hardware
       risk: into the trace, but without the ~6 ms disk commit. */
    trace_line(msg, level != ISA8888_LOG_STATS);
    if (level == ISA8888_LOG_STATS) return;
    if (level == ISA8888_LOG_DEBUG)
        LOG(LOG_MISC, LOG_DEBUG)("ISA8888: %s", msg);
    else
        LOG_MSG("ISA8888: %s%s", level == ISA8888_LOG_ERROR ? "ERROR: " : "", msg);
}

/* ---- DOSBox-X callbacks ---- */

static bool trace_io_on(void) { return isa.trace_io && isa.trace != NULL; }

/* trace io = true (2026-12-14, the first NE2000 run froze the PC with no
   log): each guest access is written and committed to the trace file before
   it reaches the card, so after a freeze the last line is the access that
   hung.  Each line costs a few ms of disk commit: diagnosis only. */
static void isa8888_irq_used(void);
static void isa8888_ahead_drain(void);
static Bitu isa8888_port_read(Bitu port, Bitu iolen) {
    if (!isa.br) return iolen == 2 ? 0xFFFF : 0xFF;
    if (!isagfx.br) {
        if (isa.ahead_on) isa8888_ahead_drain();
        isa8888_wide_flush();
    }
    isa8888_irq_used();
    isa8888_vga_flush();
    if (isapm.on) isa8888_ram_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "IO in  %03X w%u ...", (unsigned)port, (unsigned)iolen); trace_line(m, false); }
    /* Word handlers: card = ne2k (the 16-bit data port) and vga. */
    const Bitu v = iolen == 2 ? (Bitu)isa8888_io_read16(isa.br, (uint16_t)port) : (Bitu)isa8888_io_read(isa.br, (uint16_t)port);
    if (isa.trace_io) { sprintf(m, "IO in  %03X = %0*X", (unsigned)port, iolen == 2 ? 4 : 2, (unsigned)v); trace_line(m, false); }
    return v;
}

static void isa8888_pm_command(uint8_t c);
/* midi irq: the port takes some 60 us to ask for the next event of a chord:
   look at it every 0.1 ms for 1 ms after the game wrote to it. */
static struct { int left = 0; bool set = false, unmasked = false; } isamidi;
static void isa8888_midi_event(Bitu /*val*/) {
    isamidi.set = false;
    if (!isa.br || --isamidi.left < 0 || !isa8888_midi_poll(isa.br)) return;
    isamidi.set = true;
    PIC_AddEvent(isa8888_midi_event, 0.1);
}
static void isa8888_midi_written(bool command) {
    if (isa.cfg.midi_irq < 0) return;
    /* the PC's BIOS leaves IRQ 9 open, and games count on that (DOSBox-X's own port does the same) */
    if (command && !isamidi.unmasked) {
        isamidi.unmasked = true;
        PIC_SetIRQMask((unsigned int)isa.cfg.midi_irq, false);
    }
    isamidi.left = 10;
    if (isamidi.set) return;
    isamidi.set = true;
    PIC_AddEvent(isa8888_midi_event, 0.1);
}

static void isa8888_port_write(Bitu port, Bitu val, Bitu iolen) {
    if (!isa.br) return;
    if (!isagfx.br) {
        if (isa.ahead_on) { isa.ahead->put((unsigned)port, 1, (uint32_t)(val & 0xFFu)); return; }
        isa8888_wide_flush();
    }
    isa8888_irq_used();
    isa8888_vga_flush();
    if (isapm.on) isa8888_ram_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "IO out %03X w%u = %0*X ...", (unsigned)port, (unsigned)iolen, iolen == 2 ? 4 : 2, (unsigned)val); trace_line(m, false); }
    if (iolen == 2) isa8888_io_write16(isa.br, (uint16_t)port, (uint16_t)val);
    else isa8888_io_write(isa.br, (uint16_t)port, (uint8_t)val);
    if ((port & ~1u) == 0x330) isa8888_midi_written(port == 0x331);
    if (isapm.on && port == 0x2A0) isa8888_pm_command((uint8_t)val);
}

/* wide ports (generic): 16-bit and 32-bit writes wait here and go to the card in
   one driver call, before anything else reaches it and at the latest at the next
   1 ms tick.  Without PORT_BATCH in the driver each is a call of its own. */
static const isa8888_backend &wide_be(void) { return isagfx.br ? isagfx.be : isa.be; }
static Bitu isa8888_gfx_read(Bitu port, Bitu iolen);
static void isa8888_wide_send(void *, const isa8888_port_op *ops, unsigned n) {
    isa.posts += n;
    ++isa.post_calls;
    if (isa8888_port_write_batch(wide_br(), ops, n)) return;
    isa.post_calls += n - 1u;
    for (unsigned i = 0; i < n; i++) {
        const isa8888_port_op &o = ops[i];
        if (o.width == 4 ? isa8888_port_write32(wide_br(), o.port, o.value) : isa8888_port_write16(wide_br(), o.port, (uint16_t)o.value)) continue;
        for (unsigned k = 0; k < o.width; k++) isa8888_io_write(wide_br(), (uint16_t)(o.port + k), (uint8_t)(o.value >> (8u * k)));
    }
}

static void isa8888_wide_flush(void) {
    const unsigned n = isa.post_n;
    if (!n) return;
    isa.post_n = 0;
    if (wide_br()) isa8888_wide_send(NULL, isa.post, n);
}

/* The same, but the guest goes on meanwhile (isa8888_ahead).  A program that
   knows of it asks: a 16-bit read of the last two wide ports is A888h then, and
   from there on all writes to the card go through the line, and a read of the
   card waits for it.  A 32-bit write to the last four wide ports is a wait in
   the line, for a bit of a status port: bits, bad bits << 8, port << 16.  A
   32-bit read there does not wait: the writes in line, bit 31 = being dropped.
   Only this thread touches the bridge while the line is not empty. */
static void isa8888_ahead_byte(void *, unsigned port, unsigned v) { isa8888_io_write(wide_br(), (uint16_t)port, (uint8_t)v); }
static unsigned isa8888_ahead_look(void *, unsigned port) { return isa8888_io_read(wide_br(), (uint16_t)port); }
static void isa8888_ahead_begin(void *) { if (!isa.sim) isa8888_win32_thread_high(); }
static void isa8888_ahead_say(void) {
    std::vector<std::pair<int, std::string> > lines;
    {
        std::lock_guard<std::mutex> l(isa.ahead_mx);
        lines.swap(isa.ahead_log);
    }
    for (const std::pair<int, std::string> &s : lines) host_log(NULL, s.first, s.second.c_str());
}
static void isa8888_ahead_drain(void) {
    isa.ahead->drain();
    isa8888_ahead_say();
}
/* A program that asks again and again how much is in line only waits.  Its time
   goes on then, but nothing is emulated: DOSBox-X catches up with what it is
   late with, or sleeps, where it was at full load, and the sound got gaps. */
static void isa8888_ahead_rest(uint32_t n) {
    const uint32_t at = isa.ahead->written();
    const bool again = at == isa.ahead_asked;
    isa.ahead_asked = at;
    if (!again || !n || (n >> 31)) return;
    const cpu_cycles_count_t cyc = (cpu_cycles_count_t)(CPU_CycleMax / 4); /* 0.25 ms */
    CPU_Cycles -= cyc;
    CPU_IODelayRemoved += cyc;
}
static Bitu isa8888_ahead_ask(Bitu port, Bitu iolen) {
    if (wide_br() && iolen == 4 && isa.ahead_on && port + 3u == isa.wide_last) {
        const uint32_t n = isa.ahead->state();
        isa8888_ahead_rest(n);
        return n;
    }
    if (wide_br() && iolen == 2 && port + 1u == isa.wide_last && !isa.trace_io && !isamem.on) {
        if (!isa.ahead) {
            const isa8888_ahead::calls c = { isa8888_wide_send, isa8888_ahead_byte, isa8888_ahead_look, isa8888_ahead_begin, NULL };
            isa.ahead = new isa8888_ahead;
            if (!isa.ahead->start(c)) {
                delete isa.ahead;
                isa.ahead = NULL;
            } else LOG_MSG("ISA8888: wide ports: the program goes on while its writes are on their way to the card");
        }
        if (isa.ahead) {
            isa8888_wide_flush();
            isa.ahead_on = true;
            return 0xA888u;
        }
    }
    Bitu v = 0;
    for (Bitu i = 0; i < iolen; i++) v |= ((isagfx.br ? isa8888_gfx_read : isa8888_port_read)(port + i, 1) & 0xFFu) << (8u * i);
    return v;
}

/* What does not fit in one bus access goes as smaller ones, lowest port first. */
static void isa8888_wide_write(Bitu port, Bitu val, Bitu iolen) {
    if (!wide_br()) return;
    const bool in = port + iolen - 1u <= isa.wide_last;
    if (in && !isa.trace_io) {
        if (isa.ahead_on && iolen == 4 && port + 3u == isa.wide_last) {
            if (isa8888_owns_port(wide_br(), (uint16_t)(val >> 16))) isa.ahead->wait_for((unsigned)(val >> 16) & 0xFFFFu, (unsigned)val & 0xFFu, (unsigned)(val >> 8) & 0xFFu);
            return;
        }
        isa8888_irq_used();
        if (!(port & (iolen - 1u)) && (iolen == 4 ? wide_be().port_write32 != NULL : wide_be().port_write16 != NULL)) {
            if (isa.ahead_on) { isa.ahead->put((unsigned)port, (unsigned)iolen, (uint32_t)val); return; }
            isa8888_port_op &o = isa.post[isa.post_n++];
            o.port = (uint16_t)port;
            o.width = (uint8_t)iolen;
            o.reserved = 0;
            o.value = (uint32_t)val;
            if (isa.post_n == ISA8888_POST_MAX) isa8888_wide_flush();
            return;
        }
        if (iolen == 4 && !(port & 1u)) {
            isa8888_wide_write(port, val & 0xFFFFu, 2);
            isa8888_wide_write(port + 2u, (val >> 16) & 0xFFFFu, 2);
            return;
        }
    }
    for (Bitu i = 0; i < iolen; i++) io_writehandlers[0][port + i](port + i, (val >> (8u * i)) & 0xFFu, 1);
}

/* the PicoGFX's ports next to a PicoGUS */
static Bitu isa8888_gfx_read(Bitu port, Bitu /*iolen*/) {
    if (!isagfx.br) return 0xFF;
    if (isa.ahead_on) isa8888_ahead_drain();
    isa8888_wide_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "GFX in  %03X ...", (unsigned)port); trace_line(m, false); }
    const Bitu v = isa8888_io_read(isagfx.br, (uint16_t)port);
    if (isa.trace_io) { sprintf(m, "GFX in  %03X = %02X", (unsigned)port, (unsigned)v); trace_line(m, false); }
    return v;
}
static void isa8888_gfx_write(Bitu port, Bitu val, Bitu /*iolen*/) {
    if (!isagfx.br) return;
    if (isa.ahead_on) { isa.ahead->put((unsigned)port, 1, (uint32_t)(val & 0xFFu)); return; }
    isa8888_wide_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "GFX out %03X = %02X ...", (unsigned)port, (unsigned)val & 0xFFu); trace_line(m, false); }
    isa8888_io_write(isagfx.br, (uint16_t)port, (uint8_t)val);
}

static Bitu isa8888_net_read(Bitu port, Bitu iolen) {
    if (!isanet.br) return iolen == 2 ? 0xFFFF : 0xFF;
    char m[64];
    if (isa.trace_io) { sprintf(m, "NET in  %03X w%u ...", (unsigned)port, (unsigned)iolen); trace_line(m, false); }
    const Bitu v = iolen == 2 ? (Bitu)isa8888_io_read16(isanet.br, (uint16_t)port) : (Bitu)isa8888_io_read(isanet.br, (uint16_t)port);
    if (isa.trace_io) { sprintf(m, "NET in  %03X = %0*X", (unsigned)port, iolen == 2 ? 4 : 2, (unsigned)v); trace_line(m, false); }
    return v;
}

static void isa8888_net_write(Bitu port, Bitu val, Bitu iolen) {
    if (!isanet.br) return;
    char m[64];
    if (isa.trace_io) { sprintf(m, "NET out %03X w%u = %0*X ...", (unsigned)port, (unsigned)iolen, iolen == 2 ? 4 : 2, (unsigned)val); trace_line(m, false); }
    if (iolen == 2) isa8888_io_write16(isanet.br, (uint16_t)port, (uint16_t)val);
    else isa8888_io_write(isanet.br, (uint16_t)port, (uint8_t)val);
}

/* The Sound Blaster plays in real time.  A GUS access takes about 25 us then, but
   next to no DOS time, and Doom's music makes thousands a second, so the game
   fell behind the card.  The time an access took passes in DOS as well. */
static uint64_t isa8888_gus_t0(void) {
    return isagus.pair && isa8888_pair_sb_runs(isagus.pair) ? isa.be.now_us(isa.be.ctx) : 0;
}
static void isa8888_gus_charge(uint64_t t0) {
    if (!t0) return;
    uint64_t us = isa.be.now_us(isa.be.ctx) - t0;
    if (us < 2) return; /* DOSBox-X's own I/O delay */
    if (us > 1000) us = 1000;
    const cpu_cycles_count_t cyc = (cpu_cycles_count_t)((double)CPU_CycleMax * (double)us / 1000.0);
    CPU_Cycles -= cyc;
    CPU_IODelayRemoved += cyc;
    isagus.charged_us += us;
}

static Bitu isa8888_gus_read(Bitu port, Bitu /*iolen*/) {
    if (!isagus.br) return 0xFF;
    char m[64];
    if (isa.trace_io) { sprintf(m, "GUS in  %03X ...", (unsigned)port); trace_line(m, false); }
    const uint64_t t0 = isa8888_gus_t0();
    const Bitu v = isa8888_io_read(isagus.br, (uint16_t)port);
    isa8888_gus_charge(t0);
    if (t0 && isagus.reg == 0x8D && port == isagus.cfg.base + 0x105u) {
        if (!isagus.in_loop) { isagus.in_loop = true; isagus.loop_t0 = t0; isagus.ramp_loops++; }
        isagus.ramp_polls++;
        const uint32_t us = (uint32_t)(isa.be.now_us(isa.be.ctx) - isagus.loop_t0);
        if (us > isagus.ramp_max_us) isagus.ramp_max_us = us;
    }
    if (isa.trace_io) { sprintf(m, "GUS in  %03X = %02X", (unsigned)port, (unsigned)v); trace_line(m, false); }
    return v;
}

static void isa8888_gus_write(Bitu port, Bitu val, Bitu /*iolen*/) {
    if (!isagus.br) return;
    char m[64];
    if (isa.trace_io) { sprintf(m, "GUS out %03X = %02X ...", (unsigned)port, (unsigned)val); trace_line(m, false); }
    const uint64_t t0 = isa8888_gus_t0();
    isa8888_io_write(isagus.br, (uint16_t)port, (uint8_t)val);
    isa8888_gus_charge(t0);
    if (port == isagus.cfg.base + 0x103u) isagus.reg = (uint8_t)val;
    if (isagus.reg != 0x8D) isagus.in_loop = false;
}

static Bitu isa8888_vid_read(Bitu port, Bitu iolen) {
    if (!isavid.br) return iolen == 2 ? 0xFFFF : 0xFF;
    isa8888_vga_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "VID in  %03X w%u ...", (unsigned)port, (unsigned)iolen); trace_line(m, false); }
    const Bitu v = iolen == 2 ? (Bitu)isa8888_io_read16(isavid.br, (uint16_t)port) : (Bitu)isa8888_io_read(isavid.br, (uint16_t)port);
    if (isa.trace_io) { sprintf(m, "VID in  %03X = %0*X", (unsigned)port, iolen == 2 ? 4 : 2, (unsigned)v); trace_line(m, false); }
    return v;
}

static void isa8888_vid_write(Bitu port, Bitu val, Bitu iolen) {
    if (!isavid.br) return;
    isa8888_vga_flush();
    char m[64];
    if (isa.trace_io) { sprintf(m, "VID out %03X w%u = %0*X ...", (unsigned)port, (unsigned)iolen, iolen == 2 ? 4 : 2, (unsigned)val); trace_line(m, false); }
    if (iolen == 2) isa8888_io_write16(isavid.br, (uint16_t)port, (uint16_t)val);
    else isa8888_io_write(isavid.br, (uint16_t)port, (uint8_t)val);
}

/* ---- the card's memory ---- */

static void isa8888_mem_failed(uint32_t a, const char *what) {
    if (isamem.failed++ != 0) return;
    char m[120];
    sprintf(m, "card memory: %s %05X failed (a failed read is FFh to the guest); only the first is logged", what, (unsigned)a);
    LOG_MSG("ISA8888: %s", m);
    trace_line(m, true);
}

static uint32_t isa8888_mem_rd(uint32_t a, unsigned w) {
    uint8_t b[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    char m[64];
    if (!isamem.on) return 0xFFFFFFFFu;
    if (isa.trace_io) { sprintf(m, "MEM rd %05X w%u ...", (unsigned)a, w); trace_line(m, false); }
    ++isamem.reads;
    if (isamem.be.mem_read(isamem.be.ctx, a, w, b, w) != 0) {
        memset(b, 0xFF, sizeof(b));
        isa8888_mem_failed(a, "read");
    }
    /* the PicoMEM's boot code must see "PicoMEM boot" off; its own setting stays as it is */
    if (isapm.legacy && w == 1 && a == isapm.vars + PM_CONF_BOOT) b[0] = 0;
    const uint32_t v = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    if (isa.trace_io) { sprintf(m, "MEM rd %05X = %08X", (unsigned)a, (unsigned)v); trace_line(m, false); }
    return v;
}

static void isa8888_pm_wrote(uint32_t a);
static void isa8888_mem_wr(uint32_t a, unsigned w, uint32_t v) {
    const uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    if (!isamem.on) return;
    if (isa.trace_io) { char m[64]; sprintf(m, "MEM wr %05X w%u = %08X ...", (unsigned)a, w, (unsigned)v); trace_line(m, false); }
    ++isamem.writes;
    if (isamem.be.mem_write(isamem.be.ctx, a, w, b, w) != 0) isa8888_mem_failed(a, "write");
    if (isapm.up >= 0 && a <= isapm.irr && a + w > isapm.irr) isa8888_pm_wrote((v >> (8 * (isapm.irr - a))) & 0xFFu);
}

/* The PicoMEM's own RAM (expanded memory, upper memory): only the guest changes
   it, or the card during a disk command.  So writes at rising addresses go out
   together, and a read that goes on where the last one ended fetches more than
   asked.  Both end at any port access to the card, and each emulated ms. */
static void isa8888_ram_flush(void) {
    isaram.rn = 0;
    if (isaram.wn == 0) return;
    const uint32_t n = isaram.wn;
    isaram.wn = 0;
    if (!isamem.on) return;
    if (isa.trace_io) { char m[64]; sprintf(m, "MEM wr %05X w%u, %u bytes ...", (unsigned)isaram.wa, isaram.ww, (unsigned)n); trace_line(m, false); }
    ++isaram.calls;
    if (isamem.be.mem_write(isamem.be.ctx, isaram.wa, isaram.ww, isaram.wbuf, n) != 0) isa8888_mem_failed(isaram.wa, "write");
}

static uint32_t isa8888_ram_rd(uint32_t a, unsigned w) {
    uint32_t v = 0;
    if (isaram.rn == 0 || a < isaram.ra || a + w > isaram.ra + isaram.rn) {
        const bool on = a == isaram.next;
        isa8888_ram_flush();
        if (!isamem.on) return 0xFFFFFFFFu;
        uint32_t n = on ? isaram.ahead * 4u : w;
        if (n > sizeof(isaram.rbuf)) n = sizeof(isaram.rbuf);
        if (n > 0x1000u - (a & 0xFFFu)) n = 0x1000u - (a & 0xFFFu); /* the next page may be another bank's */
        isaram.ahead = n < 4u ? 4u : n;
        if (isa.trace_io) { char m[64]; sprintf(m, "MEM rd %05X w%u, %u bytes ...", (unsigned)a, w, (unsigned)n); trace_line(m, false); }
        ++isaram.calls;
        if (isamem.be.mem_read(isamem.be.ctx, a, w, isaram.rbuf, n) != 0) {
            isa8888_mem_failed(a, "read");
            return 0xFFFFFFFFu;
        }
        isaram.ra = a;
        isaram.rn = n;
    }
    ++isamem.reads;
    isaram.next = a + w;
    for (unsigned i = 0; i < w; ++i) v |= (uint32_t)isaram.rbuf[a - isaram.ra + i] << (8 * i);
    return v;
}

static void isa8888_ram_wr(uint32_t a, unsigned w, uint32_t v) {
    if (!isamem.on) return;
    isaram.rn = 0;
    if (isaram.wn != 0 && (a != isaram.wa + isaram.wn || w != isaram.ww || isaram.wn + w > sizeof(isaram.wbuf))) isa8888_ram_flush();
    if (isaram.wn == 0) { isaram.wa = a; isaram.ww = w; }
    for (unsigned i = 0; i < w; ++i) isaram.wbuf[isaram.wn++] = (uint8_t)(v >> (8 * i));
    ++isamem.writes;
}

/* An access that is not aligned goes out in bytes, as on an 8-bit bus. */
class ISA8888PageHandler : public PageHandler {
public:
    ISA8888PageHandler() : PageHandler(PFLAG_NOCODE) {}
    uint8_t readb(PhysPt addr) override { return (uint8_t)isa8888_mem_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 1); }
    void writeb(PhysPt addr, uint8_t val) override { isa8888_mem_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 1, val); }
    uint16_t readw(PhysPt addr) override {
        if (addr & 1u) return PageHandler::readw(addr);
        return (uint16_t)isa8888_mem_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 2);
    }
    void writew(PhysPt addr, uint16_t val) override {
        if (addr & 1u) PageHandler::writew(addr, val);
        else isa8888_mem_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 2, val);
    }
    uint32_t readd(PhysPt addr) override {
        if (addr & 3u) return PageHandler::readd(addr);
        return isa8888_mem_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 4);
    }
    void writed(PhysPt addr, uint32_t val) override {
        if (addr & 3u) PageHandler::writed(addr, val);
        else isa8888_mem_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 4, val);
    }
};
static ISA8888PageHandler isa8888_page_handler;

/* the same for the PicoMEM's RAM */
class ISA8888RamPageHandler : public ISA8888PageHandler {
public:
    uint8_t readb(PhysPt addr) override { return (uint8_t)isa8888_ram_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 1); }
    void writeb(PhysPt addr, uint8_t val) override { isa8888_ram_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 1, val); }
    uint16_t readw(PhysPt addr) override {
        if (addr & 1u) return PageHandler::readw(addr);
        return (uint16_t)isa8888_ram_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 2);
    }
    void writew(PhysPt addr, uint16_t val) override {
        if (addr & 1u) PageHandler::writew(addr, val);
        else isa8888_ram_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 2, val);
    }
    uint32_t readd(PhysPt addr) override {
        if (addr & 3u) return PageHandler::readd(addr);
        return isa8888_ram_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 4);
    }
    void writed(PhysPt addr, uint32_t val) override {
        if (addr & 3u) PageHandler::writed(addr, val);
        else isa8888_ram_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 4, val);
    }
};
static ISA8888RamPageHandler isa8888_ram_handler;

class ISA8888RomPageHandler : public ISA8888PageHandler {
public:
    ISA8888RomPageHandler() { flags = PFLAG_READABLE | PFLAG_HASROM; }
    HostPt GetHostReadPt(PageNum phys_page) override { return &isarom.data[((uint32_t)phys_page << 12) - isarom.base]; }
};
static ISA8888RomPageHandler isa8888_rom_handler;

/* Finds the card BIOSes in the pages (every 2 KB, as a PC does) and copies them. */
static void isa8888_rom_copy(const std::vector<uint8_t> &pages) {
    bool mine[256] = {};
    for (const uint8_t p : pages) mine[p] = true;
    isarom.data.assign(0xF0000u - isarom.base, 0xFF);
    memset(isarom.page, 0, sizeof(isarom.page));
    for (uint32_t a = isarom.base; a < 0xF0000u;) {
        uint8_t h[4], sum = 0;
        uint8_t *const d = &isarom.data[a - isarom.base];
        if (!mine[a >> 12] || isamem.be.mem_read(isamem.be.ctx, a, 1, h, 4) != 0 || h[0] != 0x55 || h[1] != 0xAA || h[2] == 0) { a += 0x800u; continue; }
        const uint32_t len = (uint32_t)h[2] * 512u;
        bool all = a + len <= 0xF0000u;
        for (uint32_t p = a >> 12; all && p <= (a + len - 1u) >> 12; ++p) all = mine[p];
        if (!all || isamem.be.mem_read(isamem.be.ctx, a, 1, d, len) != 0) { a += 0x800u; continue; }
        for (uint32_t i = 0; i < len; ++i) sum = (uint8_t)(sum + d[i]);
        if (sum != 0) {
            LOG_MSG("ISA8888: card BIOS at %05X, %u bytes: wrong checksum (%02X, not 00), so it is not copied and the PC BIOS will not start it", (unsigned)a, (unsigned)len, sum);
            a += 0x800u;
            continue;
        }
        for (uint32_t p = (a + 0xFFFu) >> 12; (p + 1u) << 12 <= a + len; ++p) isarom.page[p] = true;
        LOG_MSG("ISA8888: card BIOS at %05X, %u bytes: runs from a copy", (unsigned)a, (unsigned)len);
        if (isapm.on && !isapm.vars && len >= 0x100u && memcmp(d + 6, "PMBIOS", 6) == 0) {
            /* its interrupt routine starts with MOV byte CS:[PM_ISR],1 / PUSH BX / PUSH AX /
               INC byte CS:[..] / MOV AL,20h / OUT 20h,AL; PM_IRR is the byte before PM_ISR */
            isapm.vars = a + len;
            for (uint32_t i = 0; i + 17u <= len; ++i) {
                const uint8_t *q = d + i;
                if (q[0] == 0x2E && q[1] == 0xC6 && q[2] == 0x06 && q[5] == 1 && q[6] == 0x53 && q[7] == 0x50 && q[8] == 0x2E &&
                    q[9] == 0xFE && q[10] == 0x06 && q[13] == 0xB0 && q[14] == 0x20 && q[15] == 0xE6 && q[16] == 0x20) {
                    isapm.irr = a + (q[3] | (uint32_t)q[4] << 8) - 1u;
                    break;
                }
            }
        }
        a += (len + 0x7FFu) & ~0x7FFu;
    }
    if (isapm.on && !isapm.vars) LOG_MSG("ISA8888: no PicoMEM BIOS in its memory pages (config.txt on its card can move it: then set memory to match)");
    else if (isapm.on && !isapm.irr) LOG_MSG("ISA8888: this PicoMEM BIOS is not one the bridge knows: disks work, its interrupt (mouse, network) does not");
}

/* ---- card = picomem: its interrupt ---- */

static void isa8888_pm_line(int irq) {
    if (isapm.up == irq) return;
    if (isapm.up >= 0) host_lower_irq(NULL, (unsigned)isapm.up);
    isapm.up = irq;
    if (irq >= 0) { host_raise_irq(NULL, (unsigned)irq); ++isapm.raised; }
}

/* the guest wrote PM_IRR: 0 = its interrupt routine has started */
static void isa8888_pm_wrote(uint32_t v) {
    if (v == 0) isa8888_pm_line(-1);
}

/* Its BIOS asks for a pulse on each interrupt line (30h) to see which one is
   wired, and ends that with 31h.  The card clears its answer first and looks
   at it when the pulses end, 36 ms in all.  So DOSBox-X waits 8 ms here and then
   raises the line: a timer could come too late when the PC is busy. */
static void isa8888_pm_command(uint8_t c) {
    if (c == 0x30) {
        isapm.test = true;
        isa8888_pm_line(-1);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        isa8888_pm_line(isapm.irq);
    } else if (c == 0x31) {
        isapm.test = false;
        isa8888_pm_line(-1);
    }
}

static void isa8888_pm_tick(void) {
    if (!isapm.on || !isamem.on) return;
    isa8888_ram_flush();
    if (!isapm.irr) return;
    if (isapm.test) return;
    uint8_t want = 0, n = 0;
    if (isamem.be.mem_read(isamem.be.ctx, isapm.irr, 1, &want, 1) != 0) return;
    if (want != 1) { isa8888_pm_line(-1); return; }
    if (isapm.up >= 0) return;
    /* the line its BIOS settled on */
    if (isamem.be.mem_read(isamem.be.ctx, isapm.vars + 0x0Bu, 1, &n, 1) == 0 && (n == 3 || n == 5 || n == 6 || n == 7)) isa8888_pm_line(n);
}

/* Called from DOSBox-X's BIOS (dosbox-x-bootcard.patch) just before it starts
   its own DOS.  boot card = true starts the card's boot code (INT 19h) instead.
   A PicoMEM sets up its memory, disks and INT 13h functions in that code, so
   it always runs; without boot card it then goes on to the PC's old INT 19h,
   which is ISA8888_LegacyBoot. */
bool ISA8888_BootCard(void) {
    if ((!isa_boot_card && !isapm.irr) || !isamem.on) return false;
    const uint16_t off = mem_readw(0x19 * 4), seg = mem_readw(0x19 * 4 + 2);
    const uint32_t a = ((uint32_t)seg << 4) + off;
    if (a >= 0xF0000u || std::find(isamem.pages.begin(), isamem.pages.end(), (uint8_t)(a >> 12)) == isamem.pages.end()) {
        if (isa_boot_card) LOG_MSG("ISA8888: boot card = true, but no BIOS on the card took over the boot (INT 19h is at %04X:%04X). DOSBox-X's own DOS starts.", seg, off);
        return false;
    }
    if (isa_boot_card) LOG_MSG("ISA8888: the card's BIOS boots the guest (%04X:%04X); DOSBox-X's own DOS does not start", seg, off);
    else LOG_MSG("ISA8888: PicoMEM: its boot code sets up its memory and disks (%04X:%04X), then DOSBox-X's own DOS starts", seg, off);
    isapm.legacy = !isa_boot_card;
    reg_esp -= 6; /* what INT 19h leaves: an IRET restarts the PC */
    const PhysPt sp = ((PhysPt)SegValue(ss) << 4) + (reg_esp & 0xFFFFu);
    mem_writew(sp, 0xFFF0);
    mem_writew(sp + 2, 0xF000);
    mem_writew(sp + 4, 0x0202);
    SegSet16(cs, seg);
    reg_eip = off;
    return true;
}

/* DOSBox-X's INT 19h, called by the PicoMEM's boot code: true = its DOS starts now. */
bool VM_Boot_DOSBox_Kernel();
bool ISA8888_LegacyBoot(void) {
    if (!isapm.legacy) return false;
    isapm.legacy = false;
    reg_esp = 0xFFFCu; /* as DOSBox-X's BIOS does before it boots */
    if (((uint32_t)MEM_ConventionalPages() << 12) - 0x604u < reg_esp) reg_esp = ((uint32_t)MEM_ConventionalPages() << 12) - 0x604u;
    reg_eip = 0;
    CPU_SetSegGeneral(cs, 0x60);
    CPU_SetSegGeneral(ss, 0x60);
    return VM_Boot_DOSBox_Kernel();
}

/* "d0000-d3fff,d8000-dffff" to 4 KB pages; false: why says what is wrong. */
static bool isa8888_mem_parse(const char *s, std::vector<uint8_t> &pages, std::string &why) {
    while (*s != 0) {
        char *end = NULL;
        const unsigned long a = strtoul(s, &end, 16);
        unsigned long b = 0;
        bool ok = end != s && *end == '-';
        if (ok) {
            s = end + 1;
            b = strtoul(s, &end, 16);
            ok = end != s && (*end == 0 || *end == ',');
        }
        if (!ok || (a & 0xFFFu) != 0 || (b & 0xFFFu) != 0xFFFu || a > b) {
            why = "write it as d0000-d3fff, in whole 4 KB pages";
            return false;
        }
        if (a < 0xC8000u || b > 0xEFFFFu) {
            why = "only C8000-EFFFF can be the card's: DOSBox-X's own video card and BIOS have the rest";
            return false;
        }
        for (unsigned long p = a >> 12; p <= b >> 12; ++p) pages.push_back((uint8_t)p);
        s = *end == ',' ? end + 1 : end;
    }
    return true;
}

/* DOS must keep its own things out of the card's pages. */
static bool isa8888_mem_dos_clear(const std::vector<uint8_t> &pages, std::string &why) {
    Section_prop *dos = static_cast<Section_prop *>(control->GetSection("dos"));
    if (dos->Get_bool("umb") || std::string(dos->Get_string("ems")) != "false") {
        why = "set umb = false and ems = false in [dos]: DOS would use the same addresses";
        return false;
    }
    for (const uint8_t p : pages)
        if (p < 0xD0 && dos->Get_bool("private area in umb")) {
            why = "for C8000-CFFFF set private area in umb = false in [dos]: DOS keeps its tables there";
            return false;
        }
    return true;
}

/* After the bridge started.  Without the memory the ports work on. */
static void isa8888_mem_start(Section_prop *section, int kind, bool shared) {
    std::string conf = section->Get_string("memory");
    if (conf.empty() && isapm.on) conf = "d0000-effff"; /* BIOS, shared RAM, then its upper memory and the EMS page frame */
    std::string why;
    std::vector<uint8_t> pages;
    if (conf.empty()) return;
    if (kind != ISA8888_CARD_GENERIC && !shared)
        why = "it needs card = generic, or card = gus with floppy = true on one ISA8888";
    else if (isa8888_mem_parse(conf.c_str(), pages, why) && isa8888_mem_dos_clear(pages, why)) {
        if (shared) isa8888_share_net(isa.share, &isamem.be);
        else isamem.be = isa.be;
        if (isamem.be.mem_read == NULL || isamem.be.mem_write == NULL)
            why = "ISA memory is not open: it8888ctl mem-open, once per boot after init and before any card access (needs driver 0.5)";
    }
    if (!why.empty()) {
        LOG_MSG("ISA8888: memory = %s: %s. The guest does not see the card's memory.", conf.c_str(), why.c_str());
        trace_line("card memory: not mapped");
        return;
    }
    isamem.pages = pages;
    isamem.reads = isamem.writes = isamem.failed = 0;
    isamem.on = true;
    memset(isarom.page, 0, sizeof(isarom.page));
    if (section->Get_bool("bios copy") || isapm.on) isa8888_rom_copy(pages);
    if (!section->Get_bool("bios copy")) memset(isarom.page, 0, sizeof(isarom.page));
    isaram.rn = isaram.wn = isaram.next = 0;
    isaram.calls = 0;
    for (const uint8_t p : isamem.pages) {
        /* the PicoMEM's 8 KB after its BIOS change by themselves */
        const bool ram = isapm.vars && ((uint32_t)p << 12) >= isapm.vars + 0x2000u;
        MEM_SetPageHandler(p, 1, isarom.page[p] ? (PageHandler *)&isa8888_rom_handler : ram ? (PageHandler *)&isa8888_ram_handler : (PageHandler *)&isa8888_page_handler);
    }
    PAGING_ClearTLB();
    trace_line("card memory: mapped");
    LOG_MSG("ISA8888: guest memory %s is the card's", conf.c_str());
}

/* ---- card = vga ---- */

static void isa8888_vga_flush(void) {
    if (isavga.wn == 0) return;
    const uint32_t n = isavga.wn;
    isavga.wn = 0;
    if (!isamem.on) return;
    if (isa.trace_io) { char m[64]; sprintf(m, "MEM wr %05X w%u, %u bytes ...", (unsigned)isavga.wa, isavga.ww, (unsigned)n); trace_line(m, false); }
    ++isavga.calls;
    if (isamem.be.mem_write(isamem.be.ctx, isavga.wa, isavga.ww, isavga.wbuf, n) != 0) isa8888_mem_failed(isavga.wa, "write");
}

static void isa8888_vga_wr(uint32_t a, unsigned w, uint32_t v) {
    if (!isamem.on) return;
    if (isavga.wn != 0 && (a != isavga.wa + isavga.wn || w != isavga.ww || isavga.wn + w > sizeof(isavga.wbuf))) isa8888_vga_flush();
    if (isavga.wn == 0) { isavga.wa = a; isavga.ww = w; }
    for (unsigned i = 0; i < w; ++i) isavga.wbuf[isavga.wn++] = (uint8_t)(v >> (8 * i));
    ++isamem.writes;
}

static uint32_t isa8888_vga_rd(uint32_t a, unsigned w) {
    isa8888_vga_flush();
    return isa8888_mem_rd(a, w);
}

class ISA8888VgaPageHandler : public PageHandler {
public:
    ISA8888VgaPageHandler() : PageHandler(PFLAG_NOCODE) {}
    uint8_t readb(PhysPt addr) override { return (uint8_t)isa8888_vga_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 1); }
    void writeb(PhysPt addr, uint8_t val) override { isa8888_vga_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 1, val); }
    uint16_t readw(PhysPt addr) override {
        if (addr & 1u) return PageHandler::readw(addr);
        return (uint16_t)isa8888_vga_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 2);
    }
    void writew(PhysPt addr, uint16_t val) override {
        if (addr & 1u) PageHandler::writew(addr, val);
        else isa8888_vga_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 2, val);
    }
    uint32_t readd(PhysPt addr) override {
        if (addr & 3u) return PageHandler::readd(addr);
        return isa8888_vga_rd((uint32_t)PAGING_GetPhysicalAddress(addr), 4);
    }
    void writed(PhysPt addr, uint32_t val) override {
        if (addr & 3u) PageHandler::writed(addr, val);
        else isa8888_vga_wr((uint32_t)PAGING_GetPhysicalAddress(addr), 4, val);
    }
};
static ISA8888VgaPageHandler isa8888_vga_pages;

static void isa8888_vga_take(void);
class ISA8888VgaRomHandler : public PageHandler {
public:
    ISA8888VgaRomHandler() : PageHandler(PFLAG_NOCODE) {}
    uint8_t readb(PhysPt addr) override {
        const uint32_t o = (uint32_t)PAGING_GetPhysicalAddress(addr) - 0xC0000u;
        if (isavga.armed) isa8888_vga_take();
        if (isavga.live) return (uint8_t)isa8888_vga_rd(0xC0000u + o, 1);
        return o < isavga.rom.size() ? isavga.rom[o] : 0xFF;
    }
    void writeb(PhysPt, uint8_t) override {}
};
static ISA8888VgaRomHandler isa8888_vga_rom;

static void isa8888_vga_take(void) {
    isavga.armed = false;
    isavga.on = true;
    const isa8888_config &cfg = isavid.br ? isavid.cfg : isa.cfg;
    for (int i = 0; i < cfg.n_ranges; i++) {
        const isa8888_port_range &r = cfg.ranges[i];
        const Bitu count = (Bitu)(r.guest_last - r.guest_first) + 1u;
        (isavid.br ? isavid.rd : isa.rd)[i].Install(r.guest_first, isavid.br ? isa8888_vid_read : isa8888_port_read, IO_MB | IO_MW, count);
        (isavid.br ? isavid.wr : isa.wr)[i].Install(r.guest_first, isavid.br ? isa8888_vid_write : isa8888_port_write, IO_MB | IO_MW, count);
    }
    MEM_SetPageHandler(0xA0, 32, &isa8888_vga_pages);
    PAGING_ClearTLB();
    trace_line("VGA: the card has the guest's screen");
    if (isavga.no_bios) LOG_MSG("ISA8888: the picture is on the card's own monitor, the DOSBox-X window only takes the keyboard");
    else LOG_MSG("ISA8888: the card's video BIOS starts: the picture is on the card's own monitor from here, the DOSBox-X window only takes the keyboard");
}

/* DOSBox-X's own video sets its memory handlers again when its state changes. */
static void isa8888_vga_tick(void) {
    if (!isavga.on) return;
    isa8888_vga_flush();
    if (MEM_GetPageHandler(0xA0) != &isa8888_vga_pages || MEM_GetPageHandler(0xB8) != &isa8888_vga_pages) {
        MEM_SetPageHandler(0xA0, 32, &isa8888_vga_pages);
        PAGING_ClearTLB();
        ++isavga.retaken;
    }
}

static void isa8888_vga_map(void) {
    isamem.be = isavga.be;
    isamem.reads = isamem.writes = isamem.failed = 0;
    isamem.on = true;
    isavga.wn = 0;
    isavga.calls = 0;
    isavga.retaken = 0;
    isavga.armed = !isavga.no_bios;
    if (!isavga.no_bios || isavga.live) MEM_SetPageHandler(0xC0, (isavga.rom.size() + 0xFFFu) >> 12, &isa8888_vga_rom);
    else isavga.rom.clear();
    PAGING_ClearTLB();
}

/* The 6845's cursor address low byte reads back on every one of these cards:
   3D4h/3D5h on a color card, 3B4h/3B5h on a mono one. */
static bool isa8888_vga_crtc(uint16_t alias, uint16_t index) {
    const uint16_t p = (uint16_t)(alias + 0x400u + index);
    bool ok = true;
    uint8_t old = 0;
    if (isavga.be.port_write(isavga.be.ctx, p, 0x0F) != 0 || isavga.be.port_read(isavga.be.ctx, (uint16_t)(p + 1u), &old) != 0) return false;
    for (int i = 0; i < 2 && ok; ++i) {
        const uint8_t b = i ? 0x2A : 0x15;
        uint8_t got = 0xFF;
        ok = isavga.be.port_write(isavga.be.ctx, (uint16_t)(p + 1u), b) == 0 && isavga.be.port_read(isavga.be.ctx, (uint16_t)(p + 1u), &got) == 0 && got == b;
    }
    isavga.be.port_write(isavga.be.ctx, (uint16_t)(p + 1u), old);
    return ok;
}

/* The card's ports in the port block.  Real 3B0-3DF + alias is in the IT8888's
   DMA registers (8380-83FF).  A card that decodes 10 address bits also answers
   400h higher, as the floppy controller does at 87F0.  46E8 and 102: the VGA's
   enable ports, by their low 10 bits. */
static std::string isa8888_vga_ports(uint16_t alias) {
    char tmp[80];
    sprintf(tmp, "3b0-3bb:%x,3bf:%x,3c0-3df:%x,46e8:%x,102:%x", (unsigned)alias + 0x7B0u, (unsigned)alias + 0x7BFu, (unsigned)alias + 0x7C0u,
            (unsigned)alias + 0x6E8u, (unsigned)alias + 0x502u);
    return tmp;
}

/* Are the windows for them open?  Config reads through the driver itself. */
static bool isa8888_vga_windows(uint16_t alias, const char *setup, std::string &why) {
    static const struct { uint16_t port, len; } need[4] = { { 0x7B0, 16 }, { 0x7C0, 32 }, { 0x6E8, 8 }, { 0x500, 8 } };
    std::string values;
    for (int i = 0; i < 4 && !isa.sim; ++i)
        if (!ISA8888_WindowOpen(&isa.be, alias + need[i].port, need[i].len, &values)) {
            char m[80];
            sprintf(m, "the port window %04X-%04X is not open (", (unsigned)alias + need[i].port, (unsigned)alias + need[i].port + need[i].len - 1u);
            why = m + values + "): run " + setup + " after a full power-off";
            return false;
        }
    return true;
}

/* Reads and checks the card's BIOS.  false: why says what is wrong, and the
   guest keeps DOSBox-X's own video. */
static bool isa8888_vga_start(uint16_t alias, bool copy, const char *setup, std::string &why) {
    char m[260];
    uint8_t h[4] = { 0, 0, 0, 0 };
    const bool mono = machine == MCH_HERC || machine == MCH_MDA;
    if (machine != MCH_CGA && machine != MCH_TANDY && !mono) {
        why = "set machine in [dosbox]: cga for a VGA, EGA or CGA card, or hercules, mda or tandy";
        return false;
    }
    if (isavga.be.mem_read == NULL || isavga.be.mem_write == NULL) {
        why = std::string("ISA memory is not open: run ") + setup + " after a full power-off (needs driver 0.5)";
        return false;
    }
    std::vector<uint8_t> pages;
    for (unsigned p = 0xC0; p < 0xC8; ++p) pages.push_back((uint8_t)p);
    if (!isa8888_mem_dos_clear(pages, why)) return false;
    if (isavga.be.mem_read(isavga.be.ctx, 0xC0000u, 1, h, 4) != 0) {
        why = "the card's memory could not be read";
        return false;
    }
    const uint32_t len = (uint32_t)h[2] * 512u;
    const bool bios = h[0] == 0x55 && h[1] == 0xAA && len != 0 && len <= 0x10000u;
    const bool color = isa8888_vga_crtc(alias, 0x3D4), gray = isa8888_vga_crtc(alias, 0x3B4);
    isavga.no_bios = !bios;
    isavga.live = !copy;
    if (!bios) {
        if (!color && !gray) {
            sprintf(m, "no video BIOS at C0000 (read %02X %02X %02X, not 55 AA) and no answer at %04X or %04X: no video card there, or it decodes all 16 address bits",
                    h[0], h[1], h[2], (unsigned)alias + 0x7D4u, (unsigned)alias + 0x7B4u);
            why = m;
            return false;
        }
        LOG_MSG("ISA8888: video card with no BIOS, %s", color ? "color (CGA or Tandy type)" : "mono (Hercules or MDA type)");
        if (color ? mono : !mono)
            LOG_MSG("ISA8888: WARNING: that does not fit machine = %s: no picture until the card's type is changed", mono ? "hercules or mda" : "cga or tandy");
        isavga.rom.assign(0x8000u, 0xFF);
        isa8888_vga_map();
        return true;
    }
    if (machine != MCH_CGA) LOG_MSG("ISA8888: WARNING: the card has a BIOS, so it is a VGA or EGA type, not what machine = asks for. Change its type first (dev_vga.ps1 -Type)");
    isavga.rom.assign(len, 0xFF);
    uint8_t sum = 0;
    if (isavga.be.mem_read(isavga.be.ctx, 0xC0000u, 1, isavga.rom.data(), len) != 0) {
        why = "the card's BIOS could not be read";
        return false;
    }
    for (uint32_t i = 0; i < len; ++i) sum = (uint8_t)(sum + isavga.rom[i]);
    if (sum != 0) {
        sprintf(m, "the card's BIOS (%u bytes) has a wrong checksum (%02X, not 00): some bytes were read wrong", (unsigned)len, sum);
        why = m;
        return false;
    }
    /* Without its ports the BIOS would run and the screen stay dark: set the
       sequencer's index and read it back. */
    for (uint8_t i = 2; i <= 4 && !color && !gray; i += 2) { /* an EGA's index does not read back, but its CRTC does */
        uint8_t got = 0xFF;
        const uint16_t p = (uint16_t)(alias + 0x7C4u);
        if (isavga.be.port_write(isavga.be.ctx, p, i) != 0 || isavga.be.port_read(isavga.be.ctx, p, &got) != 0 || got == 0xFF || (got & 7) != i) {
            sprintf(m, "the card does not answer its ports at %04X-%04X (wrote %02X, read %02X): it decodes all 16 address bits, or it is switched off (card_memory.ps1 -Vga switches it on)",
                    (unsigned)alias + 0x7B0u, (unsigned)alias + 0x7DFu, i, got);
            why = m;
            return false;
        }
    }
    if (isavga.live && len < 0x8000u) isavga.rom.assign(0x8000u, 0xFF);
    isa8888_vga_map();
    LOG_MSG("ISA8888: VGA card: %u KB video BIOS at C0000, checksum good", (unsigned)(len / 1024u));
    return true;
}

static void isa8888_vga_stop(void) {
    isa8888_vga_flush();
    if (isavga.on) MEM_FreeHandler(0xA0, 32);
    if (!isavga.rom.empty()) MEM_FreeHandler(0xC0, (isavga.rom.size() + 0xFFFu) >> 12);
    if (isavga.on || !isavga.rom.empty()) PAGING_ClearTLB();
    isavga.on = isavga.armed = isavga.no_bios = isavga.live = false;
    isavga.rom.clear();
}

static void isa8888_mem_stop(void) {
    isa8888_ram_flush();
    isa8888_vga_stop();
    if (isamem.pages.empty()) return;
    for (const uint8_t p : isamem.pages) MEM_FreeHandler(p, 1);
    isamem.pages.clear();
    PAGING_ClearTLB();
}

static void isa8888_net_poll_event(Bitu /*val*/) {
    if (!isanet.br || isanet.irq_poll_us <= 0) return;
    isa8888_poll_irq(isanet.br);
    PIC_AddEvent(isa8888_net_poll_event, (double)isanet.irq_poll_us / 1000.0);
}
static void isa8888_net_poll_start(void) {
    if (isanet.irq_poll_us > 0) PIC_AddEvent(isa8888_net_poll_event, (double)isanet.irq_poll_us / 1000.0);
}

static void isa8888_gus_poll_event(Bitu /*val*/) {
    if (!isagus.br || isagus.irq_poll_us <= 0) return;
    isa8888_poll_irq(isagus.br);
    PIC_AddEvent(isa8888_gus_poll_event, (double)isagus.irq_poll_us / 1000.0);
}

static void isa8888_gus_dma_callback(DmaChannel *chan, DMAEvent event) {
    if (!isagus.br) return;
    if (event == DMA_MASKED)
        isa8888_dma_mask_event(isagus.br, chan->channum, 1);
    else if (event == DMA_UNMASKED)
        isa8888_dma_mask_event(isagus.br, chan->channum, 0);
}

static void isa8888_gus_hook_dma(void) {
    if (!isagus.br || isagus.dma_hooked || isagus.cfg.dma < 0) return;
    DmaChannel *c = GetDMAChannel((uint8_t)isagus.cfg.dma);
    if (c == NULL) return; /* 8237 not up yet; the tick retries */
    isagus.dma_hooked = true;
    c->Register_Callback(isa8888_gus_dma_callback);
}

static void isa8888_dma_callback(DmaChannel *chan, DMAEvent event) {
    if (!isa.br) return;
    if (event == DMA_MASKED)
        isa8888_dma_mask_event(isa.br, chan->channum, 1);
    else if (event == DMA_UNMASKED)
        isa8888_dma_mask_event(isa.br, chan->channum, 0);
    else if (event == DMA_READ_COUNTER)
        isa8888_sb_guest_looks(isa.br);
}

static void isa8888_hook_dma(void) {
    if (isa.dma_hooked || isa.cfg.dma < 0) return;
    DmaChannel *c = GetDMAChannel((uint8_t)isa.cfg.dma);
    if (c == NULL) return; /* 8237 not up yet; the tick retries */
    isa.dma_hooked = true;
    c->Register_Callback(isa8888_dma_callback);
    if (isa.cfg.dma16 > 0) {
        c = GetDMAChannel((uint8_t)isa.cfg.dma16);
        if (c != NULL) c->Register_Callback(isa8888_dma_callback);
        else LOG_MSG("ISA8888: dma16 = %d: DOSBox-X has no such channel (machine without a second DMA controller)", isa.cfg.dma16);
    }
}

/* gus irq poll us: an extra card IRQ status poll every this many us of
   emulated time, between the 1 ms ticks. */
static void isa8888_poll_event(Bitu /*val*/) {
    if (!isa.br || isa.irq_poll_us <= 0) return;
    isa8888_poll_irq(isa.br);
    PIC_AddEvent(isa8888_poll_event, (double)isa.irq_poll_us / 1000.0);
}
static void isa8888_poll_start(void) {
    if (isa.irq_poll_us > 0) PIC_AddEvent(isa8888_poll_event, (double)isa.irq_poll_us / 1000.0);
}

/* ---- hardware irq = true (2026-12-26): the card's real interrupt ----
   Nothing here knows the card.  The driver switches the card's interrupt line
   off when it fires and tells the thread below; the emulator's thread raises
   the guest's IRQ, the guest's own driver serves the card, and after its
   end-of-interrupt the line comes on again (core isa8888_irqline.h).  The
   bridge gets irq = -1, so it never reads the card for its status. */
#define ISAIRQ_STEP_MS 0.1 /* the emulator's look at the flag: no card access, no driver call */
static struct {
    bool on = false;            /* connected; the guest's IRQ comes from here */
    unsigned irq = 0;           /* the guest's */
    isa8888_win32_irq *hw = NULL;
    isa8888_irqline line;
    std::thread *t = NULL;
    std::mutex *mx = NULL;
    std::condition_variable *cv = NULL;
    bool go = false, quit = false;      /* under mx */
    std::atomic<bool> fired{false}, failed{false};
    double seen_ms = 0;         /* wall time of the thread's wake-up, before fired */
    double lag_sum = 0, lag_max = 0;
    double looked_us = 0;
    bool told = false;
    IO_WriteHandler *pic_wr[2] = {NULL, NULL}; /* the 8259s' own, ports 20h and A0h */
    bool pic_isr[2] = {false, false};          /* the guest selected the in-service register for reading */
    /* card = gus: the bridges raise the guest's IRQs, this only tells them when to look */
    bool wired = false;
    isa8888_irqwire wire;
    unsigned told_polled = 0;
} isairq;

static double isa8888_guest_us(void) { return (double)PIC_FullIndex() * 1000.0; }

static void isa8888_irq_used(void) {
    if (isairq.on && !isairq.wired) isa8888_irqline_used(&isairq.line, isa8888_guest_us());
}

static void isa8888_irq_main(void) {
    for (;;) {
        const int r = isa8888_win32_irq_wait(isairq.hw, 100);
        if (r == 1) {
            isairq.seen_ms = wall_ms();
            isairq.fired = true;
        } else if (r < 0) isairq.failed = true;
        std::unique_lock<std::mutex> l(*isairq.mx);
        if (r == 1) isairq.cv->wait(l, [] { return isairq.go || isairq.quit; });
        else if (r < 0) isairq.cv->wait(l, [] { return isairq.quit; });
        if (isairq.quit) return;
        if (r == 1) {
            isairq.go = false;
            l.unlock();
            if (isa8888_win32_irq_resume(isairq.hw) != 0) isairq.failed = true;
        }
    }
}

static void isa8888_irq_pic_write(Bitu port, Bitu val, Bitu iolen);

/* A command for the 8259 itself.  Its handler can change under us (a reset, or
   the first write to the port), so ours goes back in front each time. */
static void isa8888_irq_pic_hook(unsigned n) {
    const Bitu port = n ? 0xA0 : 0x20;
    if (io_writehandlers[0][port] == isa8888_irq_pic_write) return;
    isairq.pic_wr[n] = io_writehandlers[0][port];
    io_writehandlers[0][port] = isa8888_irq_pic_write;
}
static void isa8888_irq_pic_cmd(unsigned n, Bitu val) {
    isairq.pic_wr[n](n ? 0xA0 : 0x20, val, 1);
    isa8888_irq_pic_hook(n);
}

/* Our IRQ's bit in the 8259's in-service (isr) or request register.  What the
   guest selected for its own reads is put back. */
static bool isa8888_irq_pic_bit(bool isr) {
    const unsigned n = isairq.irq > 7 ? 1u : 0u;
    const Bitu port = n ? 0xA0 : 0x20;
    isa8888_irq_pic_cmd(n, isr ? 0x0B : 0x0A);
    const Bitu v = io_readhandlers[0][port](port, 1);
    isa8888_irq_pic_cmd(n, isairq.pic_isr[n] ? 0x0B : 0x0A);
    return (v >> (isairq.irq & 7u)) & 1u;
}

/* The guest's writes to 20h and A0h.  Its end-of-interrupt for our IRQ is the
   one that clears our in-service bit. */
static void isa8888_irq_pic_write(Bitu port, Bitu val, Bitu /*iolen*/) {
    const unsigned n = port == 0xA0 ? 1u : 0u;
    if ((val & 0x18) == 0x08 && (val & 0x02)) isairq.pic_isr[n] = (val & 0x01) != 0;
    const bool eoi = (val & 0x38) == 0x20 && isairq.on && n == (isairq.irq > 7 ? 1u : 0u) &&
                     isairq.line.state == ISA8888_IRQLINE_RAISED && isa8888_irq_pic_bit(true);
    isa8888_irq_pic_cmd(n, val);
    if (eoi && !isa8888_irq_pic_bit(true)) isa8888_irqline_served(&isairq.line, isa8888_guest_us());
}

static void isa8888_irq_lag(void) {
    const double lag = wall_ms() - isairq.seen_ms;
    isairq.lag_sum += lag;
    if (lag > isairq.lag_max) isairq.lag_max = lag;
}
static void isa8888_irq_go(void) {
    {
        std::lock_guard<std::mutex> l(*isairq.mx);
        isairq.go = true;
    }
    isairq.cv->notify_all();
}

/* ---- card = gus, alone or with the network card and the floppy: one wire ----
   The PicoGUS's IRQ is partly the bridge's own (the end of an upload), so its
   bridge keeps raising it, and so does the NE2000's.  They read their card
   when the wire fires (core isa8888_irqwire.h), not every few ms.  The driver
   never touches a card, so this works while DMA runs too. */
static isa8888_bridge *isa8888_irq_card(unsigned i) { return i ? isanet.br : isa.br; }
static int isa8888_irq_wire_look(void * /*ctx*/, unsigned i) { return isa8888_irq_look(isa8888_irq_card(i)); }

/* Card i is polled again, as without `hardware irq`. */
static void isa8888_irq_unwire(unsigned i) {
    if (isairq.told_polled & (1u << i)) return;
    isairq.told_polled |= 1u << i;
    isa8888_set_irq_line(isa8888_irq_card(i), 0);
    if (i) isa8888_net_poll_start(); else isa8888_poll_start();
}

static void isa8888_irq_wire_event(Bitu /*val*/) {
    if (!isairq.on) return;
    const double now = isa8888_guest_us();
    if (isairq.fired.exchange(false)) {
        isa8888_irq_lag();
        isa8888_irqwire_fired(&isairq.wire, now);
    }
    if (isa8888_irqwire_step(&isairq.wire, now, wall_ms(), isa8888_irq_wire_look, NULL)) isa8888_irq_go();
    for (unsigned i = 0; i < isairq.wire.cards; ++i)
        if (isairq.wire.polled[i] && !(isairq.told_polled & (1u << i))) {
            LOG_MSG("ISA8888: hardware irq: the %s asks for an interrupt and none arrives (is its jumper on the interrupt board on?): it is polled from now on",
                    i ? "network card" : "PicoGUS");
            isa8888_irq_unwire(i);
        }
    if (isairq.failed) {
        LOG_MSG("ISA8888: the driver no longer passes the cards' interrupt on (the PC slept, or `irq off`): they are polled from now on");
        for (unsigned i = 0; i < isairq.wire.cards; ++i) isa8888_irq_unwire(i);
        return;
    }
    PIC_AddEvent(isa8888_irq_wire_event, ISAIRQ_STEP_MS);
}

static void isa8888_irq_event(Bitu /*val*/) {
    if (!isairq.on) return;
    const double now = isa8888_guest_us();
    isa8888_irq_pic_hook(0);
    if (isairq.irq > 7) isa8888_irq_pic_hook(1);
    if (isairq.fired.exchange(false) && isa8888_irqline_fired(&isairq.line)) {
        isa8888_irq_lag();
        isairq.looked_us = now;
        host_raise_irq(NULL, isairq.irq);
    }
    /* an 8259 in auto end-of-interrupt mode gets no command: neither requested nor in service = served */
    if (isairq.line.state == ISA8888_IRQLINE_RAISED && now - isairq.looked_us >= 1000.0) {
        isairq.looked_us = now;
        if (!isa8888_irq_pic_bit(false) && !isa8888_irq_pic_bit(true)) isa8888_irqline_served(&isairq.line, now);
    }
    if (isa8888_irqline_done(&isairq.line, now)) {
        host_lower_irq(NULL, isairq.irq);
        isa8888_irq_go();
    }
    if (isairq.failed && !isairq.told) {
        isairq.told = true;
        LOG_MSG("ISA8888: the driver no longer passes the card's interrupt on (the PC slept, or `irq off`): the card gets no more IRQs in this session");
    }
    PIC_AddEvent(isa8888_irq_event, ISAIRQ_STEP_MS);
}

/* Before the bridge is made: true = connected, and the bridge must not poll.
   wired: one line for all cards, the bridges look at them (above). */
static bool isa8888_irq_open(int irq, bool wired) {
    char err[200];
    unsigned number = 0;
    if (IS_PC98_ARCH) {
        LOG_MSG("ISA8888: hardware irq: not with a PC-98 guest");
        return false;
    }
    if (!wired && (irq < 2 || irq > 15)) {
        LOG_MSG("ISA8888: hardware irq: set irq to the guest's IRQ (3 to 15). The card has no IRQ now.");
        return false;
    }
    if (isa8888_win32_irq_open(&isa.be, &isairq.hw, &number, err, sizeof(err)) != 0) {
        LOG_MSG("ISA8888: hardware irq: not used, %s.%s", err, wired || isa.cfg.card == ISA8888_CARD_NE2K ? " The card is polled instead." : "");
        return false;
    }
    isairq.irq = irq == 2 ? 9u : (unsigned)irq; /* as the PIC code does */
    memset(&isairq.line, 0, sizeof(isairq.line));
    isairq.go = isairq.quit = isairq.told = false;
    isairq.fired = isairq.failed = false;
    isairq.lag_sum = isairq.lag_max = 0;
    isairq.pic_isr[0] = isairq.pic_isr[1] = false;
    isairq.wired = wired;
    isairq.told_polled = 0;
    memset(&isairq.wire, 0, sizeof(isairq.wire));
    if (wired) LOG_MSG("ISA8888: hardware irq: the cards' real interrupt (%u in Windows): a card is only asked when it fires", number);
    else LOG_MSG("ISA8888: hardware irq: the card's real interrupt (%u in Windows) is IRQ %d in the guest, the card is not polled", number, irq);
    return true;
}

static bool isa8888_irq_run(void) {
    isairq.mx = new std::mutex;
    isairq.cv = new std::condition_variable;
    try {
        isairq.t = new std::thread(isa8888_irq_main);
    } catch (...) {
        LOG_MSG("ISA8888: hardware irq: no thread for it: %s", isairq.wired ? "the card is polled" : "the card has no IRQ in this session");
        return false;
    }
    isairq.on = true;
    if (isairq.wired) {
        isa8888_irqwire_init(&isairq.wire, isanet.br ? 2 : 1, isa8888_guest_us());
        for (unsigned i = 0; i < isairq.wire.cards; ++i) isa8888_set_irq_line(isa8888_irq_card(i), 1);
        PIC_AddEvent(isa8888_irq_wire_event, ISAIRQ_STEP_MS);
        return true;
    }
    isa8888_irq_pic_hook(0);
    if (isairq.irq > 7) isa8888_irq_pic_hook(1);
    PIC_AddEvent(isa8888_irq_event, ISAIRQ_STEP_MS);
    return true;
}

/* The DOSBox-X side; then isa8888_irq_close, which also runs at exit. */
static void isa8888_irq_unhook(void) {
    PIC_RemoveEvents(isa8888_irq_event);
    PIC_RemoveEvents(isa8888_irq_wire_event);
    for (unsigned n = 0; n < 2; ++n) {
        const Bitu port = n ? 0xA0 : 0x20;
        if (io_writehandlers[0][port] == isa8888_irq_pic_write) io_writehandlers[0][port] = isairq.pic_wr[n];
    }
    if (isairq.on && !isairq.wired && isairq.line.state != ISA8888_IRQLINE_ON) host_lower_irq(NULL, isairq.irq);
}

static void isa8888_irq_close(void) {
    isairq.on = false;
    if (isairq.t) {
        {
            std::lock_guard<std::mutex> l(*isairq.mx);
            isairq.quit = true;
        }
        isairq.cv->notify_all();
        isairq.t->join();
        delete isairq.t;
        isairq.t = NULL;
    }
    delete isairq.cv;
    delete isairq.mx;
    isairq.cv = NULL;
    isairq.mx = NULL;
    if (isairq.hw) {
        uint32_t n = 0, late = 0;
        (void)isa8888_win32_irq_count(isairq.hw, &n, &late);
        if (isairq.wired) {
            const isa8888_irqwire &w = isairq.wire;
            LOG_MSG("ISA8888: hardware irq: %u interrupts on the wire: %u from the PicoGUS%s, %u from the network card%s, %u from neither (served before the look, or a floppy controller's own); "
                    "%u times a card asked and none came; %.2f ms on average and %.2f ms at most from Windows to the look at the cards; the line waited over 2 s %u times",
                    (unsigned)n, (unsigned)w.count[0], w.polled[0] ? " (then polled)" : "", (unsigned)w.count[1], w.polled[1] ? " (then polled)" : "",
                    (unsigned)w.nobody, (unsigned)w.missed, w.fired ? isairq.lag_sum / w.fired : 0.0, isairq.lag_max, (unsigned)late);
        } else LOG_MSG("ISA8888: hardware irq: %u interrupts from the card, %u raised to the guest, %u served, %u of them with no card access; "
                "%.2f ms on average and %.2f ms at most from Windows to the guest's IRQ; the line waited over 2 s for the guest %u times",
                (unsigned)n, (unsigned)isairq.line.raised, (unsigned)isairq.line.resumed, (unsigned)isairq.line.untouched,
                isairq.line.raised ? isairq.lag_sum / isairq.line.raised : 0.0, isairq.lag_max, (unsigned)late);
        isa8888_win32_irq_close(&isa.be, isairq.hw);
        isairq.hw = NULL;
    }
}

/* backend=sim: how the guest refills its DMA buffer.  Every 1 ms tick, the
   guest's 8237 buffer is compared with a copy; the first changes are logged
   with where its 8237 position was (offsets in the guest buffer). */
static struct { uint8_t copy[65536]; uint32_t len, base; unsigned logged; bool have; } gwatch;
static void sim_guest_watch(void) {
    if (!isa.sim || isa.cfg.dma < 0 || gwatch.logged >= 80) return;
    DmaChannel *c = GetDMAChannel((uint8_t)isa.cfg.dma);
    if (c == NULL || c->masked) return;
    const uint32_t len = (uint32_t)c->basecnt + 1u, base = c->pagebase + c->baseaddr;
    if ((uint64_t)base + len > (uint64_t)MEM_TotalPages() * 4096u) return;
    if (!gwatch.have || gwatch.len != len || gwatch.base != base) {
        memcpy(gwatch.copy, MemBase + base, len);
        gwatch.len = len; gwatch.base = base; gwatch.have = true;
        char m[160];
        sprintf(m, "SIM watch: guest buffer %05Xh, %u bytes, %s", (unsigned)base, (unsigned)len, c->autoinit ? "auto-init" : "single");
        host_log(NULL, ISA8888_LOG_INFO, m);
        return;
    }
    uint32_t first = len, last = 0, nch = 0;
    for (uint32_t i = 0; i < len; ++i)
        if (MemBase[base + i] != gwatch.copy[i]) { if (first == len) first = i; last = i; nch++; }
    if (!nch) return;
    memcpy(gwatch.copy, MemBase + base, len);
    char m[200];
    sprintf(m, "SIM watch: emu %.3f ms: guest wrote %u bytes in offsets %u..%u; its 8237 at offset %u",
            (double)PIC_FullIndex(), (unsigned)nch, (unsigned)first, (unsigned)last,
            (unsigned)((uint16_t)(c->curraddr - c->baseaddr)));
    host_log(NULL, ISA8888_LOG_INFO, m);
    gwatch.logged++;
}

static void isa8888_tick_handler(void) {
    if (!isa.br) return;
    if (isa.ahead_on) {
        isa8888_ahead_say();
        /* the bridge is that thread's now; card = generic needs no tick, and the PicoGFX next to a PicoGUS none either */
        if (!isagfx.br && isa.ahead->busy()) return;
    }
    isa8888_wide_flush();
    sim_guest_watch();
    isa8888_hook_dma();
    if (isa.sim && isa.stall_ms) {
        const double t = wall_ms();
        if (isa.stall_last == 0.0)
            isa.stall_last = t;
        else if (t - isa.stall_last >= (double)isa.stall_every_ms) {
#ifdef _WIN32
            Sleep(isa.stall_ms);
#endif
            isa.stalls++;
            isa.stall_last = wall_ms();
        }
    }
    if (isa.trace_io) {
        /* every 100 ms: where the guest is, and whether the BIOS clock runs */
        static unsigned n = 0;
        if (++n % 100u == 0u) {
            char m[400];
            const unsigned gcs = (unsigned)SegValue(cs), gip = (unsigned)(reg_eip & 0xFFFFu);
            const PhysPt sp = ((PhysPt)SegValue(ss) << 4) + (reg_esp & 0xFFFFu);
            const char *cb = "";
            if (gcs == CB_SEG && gip >= CB_SOFFSET) {
                const char *d = CALLBACK_GetDescription((gip - CB_SOFFSET) / CB_SIZE);
                if (d) cb = d;
            }
            sprintf(m, "guest at %04X:%04X [%s] IF=%u AX=%04X BX=%04X CX=%04X DX=%04X SS:SP=%04X:%04X stack %04X %04X %04X %04X %04X %04X %04X %04X, BIOS ticks %u, PIC mask %02X/%02X",
                    gcs, gip, cb, GETFLAG(IF) ? 1u : 0u, (unsigned)reg_ax, (unsigned)reg_bx, (unsigned)reg_cx, (unsigned)reg_dx,
                    (unsigned)SegValue(ss), (unsigned)(reg_esp & 0xFFFFu),
                    mem_readw(sp), mem_readw(sp + 2), mem_readw(sp + 4), mem_readw(sp + 6),
                    mem_readw(sp + 8), mem_readw(sp + 10), mem_readw(sp + 12), mem_readw(sp + 14),
                    (unsigned)mem_readd(0x46C), (unsigned)IO_ReadB(0x21), (unsigned)IO_ReadB(0xA1));
            trace_line(m, false);
        }
    }
    isa8888_vga_tick();
    isa8888_pm_tick();
    isa8888_tick(isa.br);
    if (isanet.br) isa8888_tick(isanet.br);
    isa8888_gus_hook_dma();
    if (isagus.br) isa8888_tick(isagus.br);
    if (isavid.br) isa8888_tick(isavid.br);
    if (!isa.dead_reported && (isa8888_is_dead(isa.br) || (isagus.br && isa8888_is_dead(isagus.br)) ||
                               (isagfx.br && !(isa.ahead_on && isa.ahead->busy()) && isa8888_is_dead(isagfx.br)))) {
        isa.dead_reported = true;
        LOG_MSG("ISA8888: bridge disabled. Close DOSBox-X and reboot before using the card again.");
    }
    if (isa.share && !isa.dead_reported && ++isa.share_ticks % 256u == 0u) {
        isa8888_share_stats hs;
        isa8888_share_get_stats(isa.share, &hs);
        if (hs.stopped) {
            isa.dead_reported = true;
            LOG_MSG("ISA8888: all card access stopped, for every card on this ISA8888 (a slow or refused access, see the lines above). "
                    "Close DOSBox-X and power the PC off at the wall for 30 s before using the cards again.");
        }
    }
}

/* ---- lifetime ---- */

static void isa8888_close_bridge(void);
static void isa8888_stop(void) {
    ISA8888_FDC_Stop();
    PIC_RemoveEvents(isa8888_poll_event);
    PIC_RemoveEvents(isa8888_net_poll_event);
    PIC_RemoveEvents(isa8888_gus_poll_event);
    PIC_RemoveEvents(isa8888_midi_event);
    isamidi.set = isamidi.unmasked = false;
    isa8888_irq_unhook();
    isanet.rd.Uninstall();
    isanet.wr.Uninstall();
    isagfx.rd.Uninstall();
    isagfx.wr.Uninstall();
    isa8888_mem_stop();
    for (int i = 0; i < ISA8888_MAX_RANGES; i++) {
        isavid.rd[i].Uninstall();
        isavid.wr[i].Uninstall();
        isagus.rd[i].Uninstall();
        isagus.wr[i].Uninstall();
    }
    if (isa.tick_added) {
        TIMER_DelTickHandler(isa8888_tick_handler);
        isa.tick_added = false;
    }
    if (isa.dma_hooked && isa.cfg.dma >= 0) {
        DmaChannel *c = GetDMAChannel((uint8_t)isa.cfg.dma);
        if (c != NULL) c->Register_Callback(NULL);
        if (isa.cfg.dma16 > 0 && (c = GetDMAChannel((uint8_t)isa.cfg.dma16)) != NULL) c->Register_Callback(NULL);
    }
    isa.dma_hooked = false;
    if (isagus.dma_hooked) {
        DmaChannel *c = GetDMAChannel((uint8_t)isagus.cfg.dma);
        if (c != NULL) c->Register_Callback(NULL);
        isagus.dma_hooked = false;
    }
    for (int i = 0; i < ISA8888_MAX_RANGES; i++) {
        isa.rd[i].Uninstall();
        isa.wr[i].Uninstall();
    }
    isa.wide.Uninstall();
    isa.ahead_rd[0].Uninstall();
    isa.ahead_rd[1].Uninstall();
    isa8888_close_bridge();
}

/* The bridge's own shutdown: exit report, isa8888_destroy (the ring exit and
   the DDMA finish), backend close, trace.  No DOSBox-X structure is touched,
   so it also runs from the atexit handler below. */
static void isa8888_net_report(const isa8888_bridge *br, const isa8888_stats &st) {
    LOG_MSG("ISA8888: NE2000 (%s): %llu 16-bit data port reads, %llu writes; %u ISR polls by the bridge (%u skipped: guest on page 1-3), %u resets; slowest port access %u us",
            isa8888_ne_8bit(br) ? "8-bit slot" : "16-bit slot",
            (unsigned long long)st.ne_word_reads, (unsigned long long)st.ne_word_writes,
            (unsigned)st.ne_isr_polls, (unsigned)st.ne_poll_skips, (unsigned)st.ne_resets, (unsigned)st.io_us_max);
}

static void isa8888_gus_close(void) {
    if (isagus.br) {
        isa8888_stats st;
        isa8888_get_stats(isagus.br, &st);
        LOG_MSG("ISA8888: GUS next to the Sound Blaster: %llu port reads, %llu port writes, %u DMA uploads (%llu bytes, %u without TC, %u fallbacks to PIO), %u uploads by PIO (%llu bytes), %u IRQs raised to the guest, slowest port access %u us",
                (unsigned long long)st.port_reads, (unsigned long long)st.port_writes, (unsigned)st.ddma_arms,
                (unsigned long long)st.dma_bytes, (unsigned)st.ddma_timeouts, (unsigned)st.ddma_fallbacks,
                (unsigned)st.pio_uploads, (unsigned long long)st.pio_bytes, (unsigned)st.irqs_raised, (unsigned)st.io_us_max);
        isa8888_destroy(isagus.br);
        isagus.br = NULL;
    }
    if (isagus.pair) {
        isa8888_pair_stats ps;
        isa8888_pair_get_stats(isagus.pair, &ps);
        LOG_MSG("ISA8888: two sound cards on one ISA8888: %u GUS accesses while the Sound Blaster's DMA ran (%u writes, each with a read after it; %u spaced out), "
                "%u card writes in a row meanwhile (must be 0), %u reads added before a DMA start or end, %u empty reads and %u writes of an unchanged pitch kept off the bus, %.1f s of waiting passed in DOS%s",
                (unsigned)ps.gus_during_sb, (unsigned)ps.gus_writes_during_sb, (unsigned)ps.paced, (unsigned)ps.ww_during_sb,
                (unsigned)ps.guard_reads, (unsigned)ps.empty_reads, (unsigned)ps.same_freq, (double)isagus.charged_us / 1e6, ps.stopped ? "; CARD ACCESS STOPPED" : "");
        LOG_MSG("ISA8888: the game waited for the GUS's volume ramps %u times (%u looks), longest %.1f ms",
                (unsigned)isagus.ramp_loops, (unsigned)isagus.ramp_polls, (double)isagus.ramp_max_us / 1000.0);
        isa8888_pair_close(isagus.pair);
        isagus.pair = NULL;
    }
    if (isagus.sim) {
        isa8888_fdc_sim_stats fs;
        isa8888_fdc_sim_get_stats(&isagus.simc.gus, &fs);
        LOG_MSG("ISA8888: SIM two cards: %u Sound Blaster and %u GUS DMA arms; %u wrong arms, %u arms or ends right after a card write, "
                "%u card writes in a row while the Sound Blaster's channel was armed (all three must be 0); GUS: %u accesses, %u voices started, %u rule breaks%s%s",
                (unsigned)isagus.simc.arms_sb, (unsigned)isagus.simc.arms_gus, (unsigned)isagus.simc.bad_arm, (unsigned)isagus.simc.bad_last,
                (unsigned)isagus.simc.ww, (unsigned)fs.gus_accesses, (unsigned)fs.gus_voices, (unsigned)fs.rule_breaks, fs.rule_breaks ? ": " : "", fs.first_break);
        isa8888_fdc_sim_close(&isagus.simc.gus);
        isagus.sim = false;
        isa.be = isagus.simc.sb; /* the rest reports and closes the simulated Sound Blaster */
    }
}

static void isa8888_close_bridge(void) {
    ISA8888_SCSI_Stop(); /* from atexit too: what waits is written now */
    isa8888_picogfx_stop();
    if (isa.ahead) {
        isa.ahead->stop();
        isa.ahead_on = false;
        isa8888_ahead_say();
        if (isa.ahead->dropped) LOG_MSG("ISA8888: wide ports: %llu writes were dropped: the card did not take what came before them", isa.ahead->dropped);
        delete isa.ahead;
        isa.ahead = NULL;
    }
    isa8888_wide_flush();
    if (isa.posts) LOG_MSG("ISA8888: wide ports: %llu writes in %llu driver calls", isa.posts, isa.post_calls);
    isa.posts = isa.post_calls = 0;
    if (isagfx.br) {
        isa8888_stats st;
        isa8888_get_stats(isagfx.br, &st);
        LOG_MSG("ISA8888: PicoGFX: %llu port reads, %llu port writes, slowest %u us",
                (unsigned long long)st.port_reads, (unsigned long long)st.port_writes, (unsigned)st.io_us_max);
        isa8888_destroy(isagfx.br);
        isagfx.br = NULL;
    }
    isa8888_irq_close(); /* before the driver's handle goes */
    if (isamem.on) {
        isa8888_vga_flush();
        isamem.on = false;
        if (isavga.calls)
            LOG_MSG("ISA8888: VGA: the writes went out in %llu driver calls; DOSBox-X's own video took A0000-BFFFF back %u times", isavga.calls, isavga.retaken);
        if (isapm.on) LOG_MSG("ISA8888: PicoMEM: %u interrupts raised in the guest; %llu driver calls for its RAM", isapm.raised, isaram.calls);
        LOG_MSG("ISA8888: card memory: %llu reads, %llu writes, %llu failed", isamem.reads, isamem.writes, isamem.failed);
    }
    if (isanet.br) {
        isa8888_stats st;
        isa8888_get_stats(isanet.br, &st);
        LOG_MSG("ISA8888: network card: %llu port reads, %llu port writes, %u IRQs raised to the guest",
                (unsigned long long)st.port_reads, (unsigned long long)st.port_writes, (unsigned)st.irqs_raised);
        isa8888_net_report(isanet.br, st);
        isa8888_destroy(isanet.br); /* stops the NIC */
        isanet.br = NULL;
    }
    if (isavid.br) {
        isa8888_stats st;
        isa8888_get_stats(isavid.br, &st);
        LOG_MSG("ISA8888: video card: %llu port reads, %llu port writes, slowest %u us",
                (unsigned long long)st.port_reads, (unsigned long long)st.port_writes, (unsigned)st.io_us_max);
        isa8888_destroy(isavid.br);
        isavid.br = NULL;
    }
    if (isa.share) ISA8888_FDC_Stop(); /* from atexit it can still be open: it uses isa.be */
    if (isa.br) {
        isa8888_stats st;
        isa8888_finish_upload(isa.br);
        isa8888_get_stats(isa.br, &st);
        LOG_MSG("ISA8888: %llu port reads, %llu port writes, %u DDMA transfers (%llu bytes, %u without TC, %u fallbacks to PIO), %u GUS DMA requests skipped, %u IRQs raised to the guest, %u watchdog finishes",
                (unsigned long long)st.port_reads, (unsigned long long)st.port_writes,
                (unsigned)st.ddma_arms, (unsigned long long)st.dma_bytes, (unsigned)st.ddma_timeouts,
                (unsigned)st.ddma_fallbacks, (unsigned)st.gus_skips,
                (unsigned)st.irqs_raised, isa.sim ? 0u : (unsigned)isa8888_win32_watchdog_count(&isa.be));
        if (isa.cfg.card == ISA8888_CARD_NE2K) isa8888_net_report(isa.br, st);
        if (st.watch_samples)
            LOG_MSG("ISA8888: GUS voice watch: %u positions read, %u found a voice over 1 KB past its end",
                    (unsigned)st.watch_samples, (unsigned)st.watch_escapes);
        if (st.sb_ring_arms)
            LOG_MSG("ISA8888: SB session ring: %u armed (%u late, no 40h first), %u host ring writes; guest IRQs %u from the card's block end (mixer 82h, %u reads), %u from time; %u DDMA calls refused mid-session (must be 0)",
                    (unsigned)st.sb_ring_arms, (unsigned)st.sb_late_arms, (unsigned)st.sb_ring_writes,
                    (unsigned)st.sb_irq_card, (unsigned)st.sb_mixer_polls, (unsigned)st.sb_irq_timed,
                    (unsigned)st.sb_ring_ddma_late);
        if (isa.cfg.dma16 > 0)
            LOG_MSG("ISA8888: SB16 16-bit sound (dma16 = %d): %u transfers started, %u of them over the card's DMA %d; the ring changed or armed anew %u times",
                    isa.cfg.dma16, (unsigned)st.sb16_w16_starts, (unsigned)st.sb16_ch5_starts, isa.cfg.dma16, (unsigned)st.sb16_ch_switches);
        if (st.sb_ring_arms)
            LOG_MSG("ISA8888: SB card writes while the card was in a transfer: %u by the bridge on its own (must be 0), %u the game's own, %u the bridge's stop at exit; %u mixer polls skipped (the game's mixer index was on the card); %u mixer index restores to 82h (sb mixer restore%s)",
                    (unsigned)st.sb_bridge_writes_dma, (unsigned)st.sb_guest_writes_dma, (unsigned)st.sb_exit_writes_dma,
                    (unsigned)st.sb_mixer_skipped, (unsigned)st.sb_mix_restores, isa.cfg.sb_mixer_restore ? "=true" : " off");
        if (st.sb_ring_arms || st.sb_protect_reads)
            LOG_MSG("ISA8888: SB read after write: %u card writes while the card was in a transfer, %u card writes right after another card write with no read between (must be 0); "
                    "%u reads of base+0 after a card write (%u during a transfer)%s%s",
                    (unsigned)st.sb_writes_dma_all, (unsigned)st.sb_ww_dma, (unsigned)st.sb_protect_reads, (unsigned)st.sb_protect_reads_dma,
                    isa.cfg.sb_opl_read_after_write ? "" : "; \"sb opl read after write\" OFF",
                    isa.cfg.sb_read_after_write_dma ? "" : "; \"sb read after write during transfer\" OFF");
        if (st.sb_opl_writes || st.sb_opl_reads || st.sb_opl_reads_local)
            LOG_MSG("ISA8888: AdLib (388h-38Bh to the card's OPL at base+0..3): %u writes (%u while the card was in a transfer), "
                    "%u status reads from the card (timer running or \"sb opl status from card\"), %u answered by the bridge (the card's timers-off status), "
                    "%u reads of 389h/38Bh answered by the bridge; %u writes reached the card (%u repeated values and %u selects not sent%s)",
                    (unsigned)st.sb_opl_writes, (unsigned)st.sb_opl_writes_dma, (unsigned)st.sb_opl_reads, (unsigned)st.sb_opl_status_local,
                    (unsigned)st.sb_opl_reads_local, (unsigned)st.sb_opl_card_writes, (unsigned)st.sb_opl_data_skipped,
                    (unsigned)st.sb_opl_sel_skipped, isa.cfg.sb_opl_all_writes ? "; \"sb opl all writes\" on" : "");
        if (st.sb_opl_writes)
            LOG_MSG("ISA8888: AdLib detail: first card status %02Xh%s; %u key-on writes, %u of them with the carrier at level 3Fh (silent), average carrier level %.1f "
                    "(0 loudest, 63 silent); %u writes to bank 2 (38Ah/38Bh); OPL3 enable 105h %s%s",
                    (unsigned)(st.sb_opl_status_first ? st.sb_opl_status_first - 1u : 0u), st.sb_opl_status_first ? "" : " (never read)",
                    (unsigned)st.sb_opl_keyons, (unsigned)st.sb_opl_keyons_silent,
                    st.sb_opl_keyons ? (double)st.sb_opl_keyon_tl_sum / (double)st.sb_opl_keyons : 0.0,
                    (unsigned)st.sb_opl_bank2, st.sb_opl_reg105 ? "last written " : "never written",
                    st.sb_opl_reg105 ? (st.sb_opl_reg105 - 1u ? "01h (on)" : "00h (off)") : "");
        if (isa.cfg.card == ISA8888_CARD_SB) {
            /* every DSP command the game sent, by value; "?" = one the bridge neither acts on nor knows to be harmless */
            static const uint8_t known[] = {0x04,0x0E,0x0F,0x10,0x14,0x16,0x17,0x1C,0x1F,0x20,0x24,0x2C,0x40,0x41,0x42,0x48,
                                            0x74,0x75,0x76,0x77,0x7D,0x7F,0x80,0x90,0x91,0x98,0x99,0xD0,0xD1,0xD3,0xD4,0xD5,0xD6,
                                            0xD8,0xD9,0xDA,0xE0,0xE1,0xE2,0xE3,0xE4,0xE8,0xF2,0xF3,0xF8,
                                            0xF9,0xFA}; /* F9h/FAh: 8051 RAM read/write (2026-12-14) */
            std::string list;
            unsigned unk = 0, total = 0;
            for (unsigned c = 0; c < 256; ++c) {
                bool k = (c >= 0xB0 && c <= 0xCF);
                char b[32];
                if (!st.sb_dsp_cmd_n[c]) continue;
                for (size_t i = 0; i < sizeof(known) && !k; ++i) k = known[i] == c;
                if (!k) unk++;
                total += st.sb_dsp_cmd_n[c];
                snprintf(b, sizeof(b), "%s%02Xh x%u%s", list.empty() ? "" : ", ", c, (unsigned)st.sb_dsp_cmd_n[c], k ? "" : " ?");
                list += b;
            }
            if (total)
                LOG_MSG("ISA8888: SB DSP commands from the game: %s; %u unknown to the bridge (marked ?)", list.c_str(), unk);
            if (st.sb_ring_arms)
                LOG_MSG("ISA8888: SB session: %u transfers started, %u time constant changes (no re-arm), %u DSP resets by the game while the ring was armed; "
                        "%u single-cycle transfers longer than the guest's looping 8237 buffer, %u started with the guest's channel masked",
                        (unsigned)st.sb_ses_starts, (unsigned)st.sb_rate_changes, (unsigned)st.sb_ses_resets,
                        (unsigned)st.sb_ses_sc_loop, (unsigned)st.sb_ses_masked_start);
        }
        if (isa.cfg.sb_hold)
            LOG_MSG("ISA8888: SB reserve: the card plays %.1f ms behind the game's 8237; it was more than a block late at %u block ends, by %u bytes at most, and the reserve ran out at %u; %u block ends from the clock, %u game IRQs confirmed by the bridge, %u repeated",
                    isa.cfg.sb_lag_us / 1000.0, (unsigned)st.sb_late_looks, (unsigned)st.sb_hold_max, (unsigned)st.sb_hold_full, (unsigned)st.sb_irq_clock, (unsigned)st.sb_irq_shown, (unsigned)st.sb_irq_again);
        if (st.sb_irq_card)
            LOG_MSG("ISA8888: SB card IRQs against the bridge's clock: estimate minus block end %+d to %+d bytes; %u seen after a stall or a held poll (position kept from the clock), "
                    "%u block ends found merged into one card IRQ (each one, the game got its own IRQ)",
                    (int)st.sb_irq_err_min, (int)st.sb_irq_err_max, (unsigned)st.sb_irq_late, (unsigned)st.sb_irq_merged);
        if (isa.cfg.sb_clock_steer && st.sb_ring_arms)
            LOG_MSG("ISA8888: SB clock steer: firmware rate %+d ppm against the nominal (last transfer), steering %+d ppm from %u fresh card IRQ pairs; %u block ends not counted as merged (the clock within a block + 5 ms)",
                    (int)st.sb_clock_model_ppm, (int)st.sb_clock_steer_ppm, (unsigned)st.sb_clock_steer_updates, (unsigned)st.sb_irq_merge_held);
        if (st.sb_irq_card > st.sb_irq_late)
            LOG_MSG("ISA8888: SB card IRQs seen fresh (%u, polled every tick since the last one): estimate minus block end %+d to %+d bytes (the clock's own error; the range above also holds IRQs seen late after a held poll)",
                    (unsigned)(st.sb_irq_card - st.sb_irq_late), (int)st.sb_irq_fresh_min, (int)st.sb_irq_fresh_max);
        if (isa.cfg.sb_self_ack)
            LOG_MSG("ISA8888: SB self ack: %u card IRQs acknowledged by the bridge, %u game 2xEh reads answered without the card",
                    (unsigned)st.sb_self_acks, (unsigned)st.sb_guest_acks_local);
        if (st.sb_holds || st.sb_card_stops)
            LOG_MSG("ISA8888: SB channel kept live on silence %u times (guest masked under a playing card); %u DSP resets by the bridge before a finish",
                    (unsigned)st.sb_holds, (unsigned)st.sb_card_stops);
        if (isa.cfg.card == ISA8888_CARD_SB && !isa.sim) {
            uint32_t bblocks = 0, breads = isa8888_win32_guard_count(&isa.be, &bblocks);
            LOG_MSG("ISA8888: SB rule 6: %u guard reads by the bridge (%u failed or slow), %u by the backend (%u failed or slow)",
                    (unsigned)st.sb_guard_reads, (unsigned)st.sb_guard_blocks, (unsigned)breads, (unsigned)bblocks);
        }
        if (isa.cfg.card == ISA8888_CARD_GUS && isa.cfg.gus_rule6_read)
            LOG_MSG("ISA8888: GUS rule 6 (gus read after write): %u reads of base+6 before DDMA arms (%u failed or slow); one more after the GF1 reset at exit, after this line",
                    (unsigned)st.gus_guard_reads, (unsigned)st.sb_guard_blocks);
        if (st.host_pauses)
            LOG_MSG("ISA8888: the PC paused DOSBox-X during %u card accesses (longest %u ms); the driver timed those accesses itself and they were fast, so no stop",
                    (unsigned)st.host_pauses, (unsigned)(st.host_pause_max_us / 1000u));
        if (!isa.sim) {
            /* Part E: the driver's own checks (no bus cycle; older drivers: no line) */
            char dsafe[400];
            if (isa8888_win32_driver_safety(&isa.be, dsafe, sizeof(dsafe)) == 0) {
                LOG_MSG("ISA8888: driver checks: %s", dsafe);
                if (isa.trace) { std::string t = std::string("driver checks: ") + dsafe; trace_line(t.c_str()); }
            }
        }
        if (st.irq_polls)
            LOG_MSG("ISA8888: %u extra GUS IRQ status polls (gus irq poll us)", (unsigned)st.irq_polls);
        if (st.dram_pokes || st.dram_reads)
            LOG_MSG("ISA8888: GUS DRAM pokes %u, peeks %u (%u of bytes the guest had written), %u peeks gave a different value",
                    (unsigned)st.dram_pokes, (unsigned)st.dram_reads,
                    (unsigned)st.dram_reads_known, (unsigned)st.dram_read_mismatches);
        if (st.gus_async_uploads)
            LOG_MSG("ISA8888: GUS uploads in the background: %u, the game waited for the end of %u (%llu us in all), %u of its port writes held until the end",
                    (unsigned)st.gus_async_uploads, (unsigned)st.gus_async_joins,
                    (unsigned long long)st.gus_async_join_us, (unsigned)st.gus_async_queued);
        if (st.gus_deferred)
            LOG_MSG("ISA8888: %u GUS uploads came during a floppy track and waited for its end while the game ran on (%llu ms in all, longest %u ms); the game itself had to wait for %u of them",
                    (unsigned)st.gus_deferred, (unsigned long long)(st.gus_deferred_us / 1000u),
                    (unsigned)(st.gus_deferred_max_us / 1000u), (unsigned)st.gus_deferred_joins);
        if (st.pio_uploads)
            LOG_MSG("ISA8888: %u GUS uploads by PIO (%llu bytes, %llu changed and written)",
                    (unsigned)st.pio_uploads, (unsigned long long)st.pio_bytes,
                    (unsigned long long)st.pio_written);
        if (st.batches)
            LOG_MSG("ISA8888: GUS port batches: %u calls, %llu port writes, %llu us in all", (unsigned)st.batches,
                    (unsigned long long)st.batch_ops, (unsigned long long)st.batch_us);
        if (st.gap_waits)
            LOG_MSG("ISA8888: GUS voice register gap: %u waits, %llu us in all", (unsigned)st.gap_waits,
                    (unsigned long long)st.gap_us);
        if (st.pio_verify_bad)
            LOG_MSG("ISA8888: %u GUS PIO verify mismatches", (unsigned)st.pio_verify_bad);
        {
            const unsigned long long n = st.port_reads + st.port_writes;
            LOG_MSG("ISA8888: port access time: %llu us total, %llu us average, %u us slowest",
                    (unsigned long long)st.io_us_total, n ? (unsigned long long)(st.io_us_total / n) : 0ull,
                    (unsigned)st.io_us_max);
        }
        isa8888_destroy(isa.br); /* finishes any armed channel first */
        isa.br = NULL;
        upl_stop();
    }
    isa8888_gus_close(); /* after the Sound Blaster has let go of the DMA */
    if (isa.share) {
        isa8888_share_stats hs;
        isa8888_share_get_stats(isa.share, &hs);
        LOG_MSG("ISA8888: one ISA8888 for the PicoGUS and the cards next to it: %u PicoGUS DMA uploads and %u floppy DMA transfers in turn; "
                "%u uploads waited for the floppy (%llu ms in all, longest %u ms), %u floppy accesses waited for an upload; "
                "%u PicoGUS accesses while the floppy's DMA ran (%u spaced out), %u FDC status reads added before DMA%s",
                (unsigned)hs.card_turns, (unsigned)hs.fdc_turns, (unsigned)hs.card_waits, (unsigned long long)hs.card_wait_ms,
                (unsigned)hs.card_wait_max_ms, (unsigned)hs.fdc_waits, (unsigned)hs.card_during_fdc, (unsigned)hs.paced,
                (unsigned)hs.guard_reads, hs.stopped ? "; CARD ACCESS STOPPED" : "");
        if (hs.net_accesses)
            LOG_MSG("ISA8888: the network or video card on the same ISA8888: %u accesses, %u of them while the floppy's DMA ran, %u waited for a PicoGUS upload",
                    (unsigned)hs.net_accesses, (unsigned)hs.net_during_fdc, (unsigned)hs.net_waits);
        if (hs.gfx_calls)
            LOG_MSG("ISA8888: the PicoGFX on the same ISA8888: %u driver calls, %u of them while the floppy's DMA ran, %u waited for a PicoGUS upload (longest %u ms), %u let the other cards go first",
                    (unsigned)hs.gfx_calls, (unsigned)hs.gfx_during_fdc, (unsigned)hs.gfx_waits, (unsigned)hs.gfx_wait_max_ms, (unsigned)hs.gfx_yields);
        isa8888_share_close(isa.share);
        isa.share = NULL;
        delete isa.share_mx;
        isa.share_mx = NULL;
    }
    if (isa.backend_open && isasim.on) {
        isa8888_fdc_sim_stats fs;
        isa8888_fdc_sim_get_stats(&isasim.cards, &fs);
        LOG_MSG("ISA8888: SIM PicoGUS and floppy: %u uploads, %u PicoGUS accesses (%u while the floppy's DMA ran), %u sectors read; video card: %llu port and %llu memory calls; %u rule breaks%s%s",
                (unsigned)fs.gus_uploads, (unsigned)fs.gus_accesses, (unsigned)fs.gus_while_fdc, (unsigned)fs.sectors_moved,
                isasim.video_ports, isasim.video_mem, (unsigned)fs.rule_breaks, fs.rule_breaks ? ": " : "", fs.first_break);
        isa8888_fdc_sim_close(&isasim.cards);
        if (isasim.video.ctx) isa8888_vga_sim_close(&isasim.video);
        isasim.on = false;
        isa.backend_open = false;
    }
    if (isa.backend_open && isa.sim && isa.cfg.card == ISA8888_CARD_VGA) {
        isa8888_vga_sim_close(&isa.be);
        isa.backend_open = false;
    }
    if (isa.backend_open && isa.sim && isapm.on) {
        isa8888_picomem_sim_stats ps;
        isa8888_picomem_sim_get_stats(&isa.be, &ps);
        LOG_MSG("ISA8888: SIM PicoMEM: %u commands (%u unknown), %u sectors read, %u written, IRQ %u found, %u interrupts asked for, %u done, %u EMS page changes",
                (unsigned)ps.commands, (unsigned)ps.unknown_commands, (unsigned)ps.sectors_read, (unsigned)ps.sectors_written,
                (unsigned)ps.irq, (unsigned)ps.irq_requests, (unsigned)ps.irq_acks, (unsigned)ps.ems_maps);
        isa8888_picomem_sim_close(&isa.be);
        isa.backend_open = false;
    }
    if (isa.backend_open && isa.sim) {
        isa8888_sim_stats ss;
        isa8888_sim_get_stats(&isa.be, &ss);
        LOG_MSG("ISA8888: SIM card: %llu bytes played, %llu wanted with no channel, %u block IRQs, %u DSP commands, %u resets, %u mixer reads; %u host buffer writes (%llu bytes)",
                (unsigned long long)ss.played, (unsigned long long)ss.stalled, (unsigned)ss.irqs,
                (unsigned)ss.dsp_cmds, (unsigned)ss.resets, (unsigned)ss.mixer_reads,
                (unsigned)ss.dma_writes, (unsigned long long)ss.dma_write_bytes);
        LOG_MSG("ISA8888: SIM card against guest memory (a real SB + 8237): %llu bytes compared, %llu differed in %u runs (first at transfer byte %llu)",
                (unsigned long long)ss.compared, (unsigned long long)ss.mismatched, (unsigned)ss.mismatch_runs,
                (unsigned long long)ss.first_mismatch);
        if (ss.opl_addr_writes || ss.opl_data_writes || ss.opl_status_reads)
            LOG_MSG("ISA8888: SIM card OPL: %u register selects, %u data writes (%u to the timer registers), %u status reads; "
                    "data writes came in %u 1 ms slices, at most %u in one 1 ms slice, at most %u in one 10 ms slice",
                    (unsigned)ss.opl_addr_writes, (unsigned)ss.opl_data_writes, (unsigned)ss.opl_timer_writes, (unsigned)ss.opl_status_reads,
                    (unsigned)ss.opl_ticks, (unsigned)ss.opl_max_per_tick, (unsigned)ss.opl_max_per_10ms);
        LOG_MSG("ISA8888: SIM card speaker (SB 2.0 rule: D1h on, D3h and DSP reset off): %u D1h, %u D3h; %llu of %llu bytes played with the speaker OFF after the first D1h%s; %llu before it (detection transfers, silent on any SB 2.0)",
                (unsigned)ss.speaker_ons, (unsigned)ss.speaker_offs, (unsigned long long)ss.played_muted, (unsigned long long)ss.played,
                ss.played_muted ? " (silent on the PicoGUS)" : "", (unsigned long long)ss.played_muted_early);
        LOG_MSG("ISA8888: SIM card: %u card writes while it played, %u of them right after another card write with no read between (the wedge pattern)",
                (unsigned)ss.writes_playing, (unsigned)ss.ww_playing);
        if (isa.pe_n)
            LOG_MSG("ISA8888: SIM position: card byte minus the guest's 8237 position over %llu bytes: mean %+.1f, min %+lld, max %+lld; "
                    "|error| 64-127: %llu, 128-255: %llu, 256 or more: %llu (a game writing the next block sees stale data beyond its lead); %u injected emulator stalls, %llu bytes played in catch-up bursts not counted",
                    (unsigned long long)isa.pe_n, (double)isa.pe_sum / (double)isa.pe_n, (long long)isa.pe_min, (long long)isa.pe_max,
                    (unsigned long long)isa.pe_64, (unsigned long long)isa.pe_128, (unsigned long long)isa.pe_256, (unsigned)isa.stalls, (unsigned long long)isa.pe_burst);
        sim_off_end();
        if (isa.off_n)
            LOG_MSG("ISA8888: SIM ring offset: the card's byte k came from the bridge's transfer byte k%+lld..k%+lld (%llu bytes, %llu transfers); "
                    "within one transfer it moved at most %lld bytes (%llu transfers moved more than 2; %llu kept the offset of the transfer before, so only the others are listed above): a constant offset is latency, not wrong data",
                    (long long)isa.off_min, (long long)isa.off_max, (unsigned long long)isa.off_n, (unsigned long long)isa.off_xfers,
                    (long long)isa.off_moved_max, (unsigned long long)isa.off_moved, (unsigned long long)isa.off_same);
        if (isa.tap_used || isa.tap_miss)
            LOG_MSG("ISA8888: SIM reference from the bridge's 8237 tap (guest memory when the guest's 8237 passed each byte): %llu bytes; "
                    "%llu card bytes not compared (the guest's 8237 view had not reached them yet)",
                    (unsigned long long)isa.tap_used, (unsigned long long)isa.tap_miss);
        if (ss.held)
            LOG_MSG("ISA8888: SIM card (sim ack wait): %llu sample times (%.1f s) spent holding for an acknowledgement",
                    (unsigned long long)ss.held, (double)ss.held / 11111.0);
        isa8888_sim_close(&isa.be);
        isa.backend_open = false;
    }
    if (isa.backend_open) {
        isa8888_win32_close(&isa.be);
        isa.backend_open = false;
    }
    if (isa.trace) {
        trace_line("bridge stopped");
        fclose(isa.trace);
        isa.trace = NULL;
    }
}

/* 2026-12-13 (Scream Tracker 3 in the simulator: "E_Exit: Ran out of
   CacheBlocks"): DOSBox-X's E_Exit shows its message box, then calls exit(1),
   past the exit functions, so ISA8888_ShutDown never ran and a card session
   would have been left armed with the card in a transfer.  exit() still runs
   atexit handlers: this one stops the bridge the normal way (ring exit, DDMA
   finish).  After a normal shutdown isa.br is NULL and it does nothing.  While
   the message box is up the emulator is stopped and the card plays on from the
   ring (old data) until OK is pressed.  A crash or a kill runs no handler:
   dev_sb.ps1 then finds no "SB ring exit" line and writes the card-state marker. */
static uint64_t host_guest_us(void *) { return (uint64_t)isa8888_guest_us(); }

/* the CD-ROM drive (isa8888_cd.cpp) uses the ports as a program would: through
   the bridge, so what the card's profile needs around an access is done */
static int cd_rd(void *, uint16_t p, uint8_t *v) {
    if (!isa.br || isa8888_is_dead(isa.br)) return 1;
    *v = isa8888_io_read(isa.br, p);
    return isa8888_is_dead(isa.br) ? 1 : 0;
}
static int cd_wr(void *, uint16_t p, uint8_t v) {
    if (!isa.br || isa8888_is_dead(isa.br)) return 1;
    isa8888_io_write(isa.br, p, v);
    return isa8888_is_dead(isa.br) ? 1 : 0;
}
/* one 16-bit cycle, for a port that is 16 bits wide (isa8888_scsi.cpp) */
static int cd_rd16(void *, uint16_t p, uint16_t *v) {
    return isa.br && isa8888_port_read16(isa.br, p, v) ? 0 : 1;
}
static int cd_wr16(void *, uint16_t p, uint16_t v) {
    return isa.br && isa8888_port_write16(isa.br, p, v) ? 0 : 1;
}
static uint64_t cd_now(void *) { return isa.be.now_us(isa.be.ctx); }
bool ISA8888_PortCalls(isa8888_backend *be, unsigned first, unsigned last) {
    if (!isa.br || isa8888_is_dead(isa.br)) return false;
    for (; first <= last; ++first)
        if (!isa8888_owns_port(isa.br, (uint16_t)first)) return false;
    memset(be, 0, sizeof(*be));
    be->port_read = cd_rd;
    be->port_write = cd_wr;
    if (isa.be.port_read16 && isa.be.port_write16) {
        be->port_read16 = cd_rd16;
        be->port_write16 = cd_wr16;
    }
    be->now_us = cd_now;
    return true;
}

static bool isa8888_atexit_added = false;
static void isa8888_atexit(void) {
    if (!isa.br && !isa.backend_open) return;
    LOG_MSG("ISA8888: DOSBox-X is exiting past its exit functions (E_Exit or exit()): stopping the bridge from atexit");
    trace_line("atexit: DOSBox-X exiting past its exit functions; stopping the bridge");
    isa8888_close_bridge();
}

/* floppy = true: the floppy drive next to the card, behind another ISA8888 or,
   for a GUS, behind the same one.  Checked here before anything is opened for
   use (no bus cycle).  A floppy that cannot start never keeps the card from
   starting.  true = it is on the card's own ISA8888: isa8888_share_start
   starts it once the driver is open.  Not for the other cards: a Sound Blaster
   session keeps its DMA channel armed from start to end, and an NE2000 must
   have no config cycle, which every floppy DMA needs. */
static bool isa8888_start_floppy_too(Section_prop *section, int kind, const std::string &slot, const std::string &fdc_slot) {
    if (kind == ISA8888_CARD_GUS && std::string(section->Get_string("backend")) == "sim") return true; /* on the simulated card's ISA8888 */
#ifndef ISA8888_NO_DRIVER
    if (std::string(section->Get_string("backend")) != "sim") {
        isa8888_card_id main_id, fdc_id;
        char err[400] = "";
        if (fdc_slot.empty()) {
            ISA8888_FDC_Refuse("floppy = true needs fdc slot: which ISA8888 has the floppy controller (28.1, asm1083, ...)");
            return false;
        }
        if (isa8888_win32_find_card(fdc_slot.c_str(), &fdc_id, err, sizeof(err)) != 0) {
            ISA8888_FDC_Refuse(err);
            return false;
        }
        /* a bad slot for the card itself is reported when the card is opened */
        if (isa8888_win32_find_card(slot.c_str(), &main_id, NULL, 0) == 0 && main_id.number == fdc_id.number) {
            if (kind == ISA8888_CARD_GUS) return true;
            ISA8888_FDC_Refuse("slot and fdc slot name the same ISA8888: that works with card=gus only, this card needs its own");
            return false;
        }
    }
#endif
    (void)slot; (void)kind;
    ISA8888_FDC_Start(section, fdc_slot.c_str());
    return false;
}

static void share_lock(void *m) {
    isa_share_mutex *x = (isa_share_mutex *)m;
    ++x->wanted;
    x->m.lock();
    --x->wanted;
}
static void share_unlock(void *m) { ((isa_share_mutex *)m)->m.unlock(); }
/* the PicoGFX's side: after everyone who waits, but not for longer than 2 ms */
static void share_lock_low(void *m) {
    isa_share_mutex *x = (isa_share_mutex *)m;
    if (x->wanted.load()) {
        const std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
        while (x->wanted.load() && std::chrono::steady_clock::now() - from < std::chrono::milliseconds(2)) std::this_thread::yield();
    }
    x->m.lock();
}

/* ---- backend = sim, card = gus ---- */

static bool sim_is_video(uint16_t p) {
    const unsigned q = p & 0x3FFu;
    return isasim.video.ctx && ((q >= 0x3B0u && q < 0x3E0u) || (q & ~7u) == 0x2E8u || (q & ~7u) == 0x100u);
}
static int sim_rd(void *, uint16_t p, uint8_t *v) {
    if (!sim_is_video(p)) return isasim.cards.port_read(isasim.cards.ctx, p, v);
    ++isasim.video_ports;
    return isasim.video.port_read(isasim.video.ctx, p, v);
}
static int sim_wr(void *, uint16_t p, uint8_t v) {
    if (!sim_is_video(p)) return isasim.cards.port_write(isasim.cards.ctx, p, v);
    ++isasim.video_ports;
    return isasim.video.port_write(isasim.video.ctx, p, v);
}
static int sim_rd16(void *c, uint16_t p, uint16_t *v) {
    uint8_t a = 0, b = 0;
    if (sim_rd(c, p, &a) != 0 || sim_rd(c, (uint16_t)(p + 1u), &b) != 0) return -1;
    *v = (uint16_t)(a | b << 8);
    return 0;
}
static int sim_wr16(void *c, uint16_t p, uint16_t v) {
    return sim_wr(c, p, (uint8_t)v) != 0 || sim_wr(c, (uint16_t)(p + 1u), (uint8_t)(v >> 8)) != 0 ? -1 : 0;
}
static int sim_mrd(void *, uint32_t a, unsigned w, uint8_t *d, uint32_t n) { ++isasim.video_mem; return isasim.video.mem_read(isasim.video.ctx, a, w, d, n); }
static int sim_mwr(void *, uint32_t a, unsigned w, const uint8_t *d, uint32_t n) { ++isasim.video_mem; return isasim.video.mem_write(isasim.video.ctx, a, w, d, n); }
static void sim_spin(void *c, uint32_t us) {
    const uint64_t t = isa.be.now_us(c);
    while (isa.be.now_us(c) - t < us) {}
}

/* The simulated PicoGUS and floppy controller, and the video card if asked. */
static bool isa8888_sim_cards_open(Section_prop *section, uint16_t gus_base, const isa8888_vga_sim_opts *vo) {
    char err[200] = "";
    isa8888_fdc_sim_opts so;
    memset(&so, 0, sizeof(so));
    const std::string image = section->Get_string("fdc image");
    const std::vector<uint8_t> blank(368640, 0);
    if (!image.empty()) so.image = image.c_str();
    else { so.data = blank.data(); so.data_len = (uint32_t)blank.size(); }
    so.gus_base = gus_base;
    so.real_time = 1;
    if (isa8888_fdc_sim_open(&isasim.cards, &so, err, sizeof(err)) != 0) {
        LOG_MSG("ISA8888: %s", err);
        return false;
    }
    memset(&isasim.video, 0, sizeof(isasim.video));
    if (vo && isa8888_vga_sim_open(&isasim.video, vo) != 0) isasim.video.ctx = NULL;
    isasim.video_ports = isasim.video_mem = 0;
    isasim.on = true;
    isa.be = isasim.cards;
    isa.be.port_read = sim_rd;
    isa.be.port_write = sim_wr;
    isa.be.port_read16 = sim_rd16;
    isa.be.port_write16 = sim_wr16;
    isa.be.spin_us = sim_spin;
    if (isasim.video.ctx) { isa.be.mem_read = sim_mrd; isa.be.mem_write = sim_mwr; }
    return true;
}

/* The floppy controller on the card's own ISA8888: splits the open driver in
   two, one side for the bridge (card) and one for the floppy reader.  false:
   no floppy (ISAFLOP says why), and the card has the driver to itself.
   floppy = false: for the video card alone.  The module's reads of the floppy
   controller's status port are harmless with none there, and the setup for the
   video card has the window open. */
static bool isa8888_share_start(Section_prop *section, isa8888_backend *card, uint16_t alias, bool floppy) {
    std::string why;
    char err[200] = "";
    isa8888_backend side;
    isa8888_share_opts o;
    unsigned base = alias + 0x7F0u;
    if (floppy && !isa.sim) base = ISA8888_FDC_Window(section, &isa.be, why);
    if (base == 0) {
        ISA8888_FDC_Refuse(why.c_str());
        return false;
    }
    memset(&o, 0, sizeof(o));
    o.fdc_base = (uint16_t)base;
    o.lock_ctx = isa.share_mx = new isa_share_mutex;
    o.lock = share_lock;
    o.unlock = share_unlock;
    o.lock_low = share_lock_low;
    if (isa8888_share_open(&isa.share, &isa.be, &o, card, &side, err, sizeof(err)) != 0) {
        if (floppy) ISA8888_FDC_Refuse(err);
        else LOG_MSG("ISA8888: %s", err);
        delete isa.share_mx;
        isa.share_mx = NULL;
        return false;
    }
    if (!floppy) return true;
    trace_line("the floppy controller shares this ISA8888: DMA in turn");
    LOG_MSG("ISA8888: the PicoGUS and the floppy controller share this ISA8888: their DMA runs in turn");
    ISA8888_FDC_Start(section, "", &side, base);
    return true;
}

static uint16_t isa8888_net_port(Section_prop *section, const char *name, unsigned dflt) {
    const unsigned v = (unsigned)section->Get_hex(name);
    return (uint16_t)(v ? v : dflt);
}

/* net = true, after isa8888_share_start: the NE2000 through the share's third
   view.  Without its window the others run on. */
static void isa8888_net_start(Section_prop *section, uint16_t alias, const isa8888_host &host) {
    char ports[32];
    std::string values;
    isa8888_backend be;
    isa8888_config_defaults(&isanet.cfg, ISA8888_CARD_NE2K);
    isanet.cfg.base = isa8888_net_port(section, "net base", 0x300);
    isanet.cfg.irq = section->Get_int("net irq");
    isanet.cfg.dma = -1;
    isanet.cfg.status_poll_ticks = 1;
    const std::string nb = section->Get_string("ne2k bus");
    isanet.cfg.ne_bus = nb == "8" ? 8 : nb == "16" ? 16 : 0;
    if (isanet.cfg.irq == isa.cfg.irq) {
        LOG_MSG("ISA8888: net irq and irq are both %d: each card needs its own. No network card.", isanet.cfg.irq);
        return;
    }
    if (isa.sim) {
        LOG_MSG("ISA8888: backend=sim has no simulated network card");
        return;
    }
    if (!ISA8888_WindowOpen(&isa.be, alias + isanet.cfg.base, 32, &values)) {
        LOG_MSG("ISA8888: the network card's window %04X is not open (%s): set all the cards up once this boot "
                "(dev_gus_doom.ps1 -Net). No network card.", (unsigned)(alias + isanet.cfg.base), values.c_str());
        return;
    }
    sprintf(ports, "%x-%x", (unsigned)isanet.cfg.base, (unsigned)isanet.cfg.base + 0x1Fu);
    if (isa8888_config_parse_ports(&isanet.cfg, ports, alias) != 0) {
        LOG_MSG("ISA8888: bad net base %03X. No network card.", (unsigned)isanet.cfg.base);
        return;
    }
    isa8888_share_net(isa.share, &be);
    trace_line("creating the network card's bridge");
    isanet.br = isa8888_create(&isanet.cfg, &be, &host);
    if (isanet.br == NULL) {
        LOG_MSG("ISA8888: could not create the network card's bridge");
        return;
    }
    isanet.rd.Install(isanet.cfg.base, isa8888_net_read, IO_MB | IO_MW, 0x20);
    isanet.wr.Install(isanet.cfg.base, isa8888_net_write, IO_MB | IO_MW, 0x20);
    isanet.irq_poll_us = section->Get_int("ne2k irq poll us");
    if (isanet.irq_poll_us > 0 && isanet.irq_poll_us < 50) isanet.irq_poll_us = 50;
    LOG_MSG("ISA8888: ne2k card at %03Xh, IRQ %d, on the same ISA8888: guest ports %03X-%03X -> real %04X-%04X",
            (unsigned)isanet.cfg.base, isanet.cfg.irq, (unsigned)isanet.cfg.base, (unsigned)isanet.cfg.base + 0x1Fu,
            (unsigned)(alias + isanet.cfg.base), (unsigned)(alias + isanet.cfg.base) + 0x1Fu);
}

/* video = true, after isa8888_share_start and before DOSBox-X's BIOS looks for
   a video BIOS.  Without it DOSBox-X's own video stays and the rest runs on. */
static void isa8888_video_start(Section_prop *section, uint16_t alias, const isa8888_host &host) {
    std::string why;
    isa8888_config_defaults(&isavid.cfg, ISA8888_CARD_VGA);
    isavid.cfg.irq = isavid.cfg.dma = -1;
    isa8888_share_net(isa.share, &isavga.be);
    if (isa8888_config_parse_ports(&isavid.cfg, isa8888_vga_ports(alias).c_str(), alias) != 0) why = "bad port list";
    else if (isa8888_vga_start(alias, section->Get_bool("bios copy"), "dev_gus_doom.ps1 -Video", why)) {
        isavid.br = isa8888_create(&isavid.cfg, &isavga.be, &host);
        if (isavid.br == NULL) {
            why = "could not create its bridge";
            isamem.on = false;
            isa8888_vga_stop();
        }
    }
    if (!why.empty()) {
        LOG_MSG("ISA8888: video card not used: %s. DOSBox-X's own video stays.", why.c_str());
        trace_line("video: not used, DOSBox-X's own video stays");
        return;
    }
    if (isavga.no_bios) isa8888_vga_take();
    LOG_MSG("ISA8888: video card on the same ISA8888: guest ports 3B0-3DF -> real %04X-%04X", (unsigned)alias + 0x7B0u, (unsigned)alias + 0x7DFu);
}

/* gfx ports, before the share: one range of 16, its window open (a config read,
   so before any other access).  false = no PicoGFX, the reason is in the log. */
static bool isa8888_gfx_check(Section_prop *section, uint16_t alias) {
    std::string values;
    isa8888_config_defaults(&isagfx.cfg, ISA8888_CARD_GENERIC);
    isagfx.cfg.irq = isagfx.cfg.dma = -1;
    if (isa8888_config_parse_ports(&isagfx.cfg, section->Get_string("gfx ports"), alias) != 0 || isagfx.cfg.n_ranges != 1 ||
        isagfx.cfg.ranges[0].guest_last - isagfx.cfg.ranges[0].guest_first != 15) {
        LOG_MSG("ISA8888: gfx ports: it takes the PicoGFX's 16 ports, such as 2a0-2af:86a0. No PicoGFX.");
        return false;
    }
    if (!isa.sim && !ISA8888_WindowOpen(&isa.be, isagfx.cfg.ranges[0].host_first, 16, &values)) {
        LOG_MSG("ISA8888: the PicoGFX's window %04X is not open (%s): set all the cards up once this boot (it8888ctl setup). No PicoGFX.",
                (unsigned)isagfx.cfg.ranges[0].host_first, values.c_str());
        return false;
    }
    return true;
}
/* for programs that use the card themselves, after isa8888_share_start */
static bool isa8888_gfx_start(const isa8888_host &host) {
    const isa8888_port_range &r = isagfx.cfg.ranges[0];
    trace_line("creating the PicoGFX's bridge");
    isagfx.br = isa8888_create(&isagfx.cfg, &isagfx.be, &host);
    if (isagfx.br == NULL) {
        LOG_MSG("ISA8888: could not create the PicoGFX's bridge");
        return false;
    }
    isagfx.rd.Install(r.guest_first, isa8888_gfx_read, IO_MB, 16);
    isagfx.wr.Install(r.guest_first, isa8888_gfx_write, IO_MB, 16);
    LOG_MSG("ISA8888: PicoGFX on the same ISA8888: guest ports %03X-%03X -> real %04X-%04X", r.guest_first, r.guest_last, r.host_first, r.host_first + 15u);
    return true;
}

/* gus = true with card = sb, before the Sound Blaster's bridge is made: checks
   the second card's windows (config reads: before any card write) and gives
   each card its side of the open driver.  false = no second card. */
static bool isa8888_gus_open(Section_prop *section, uint16_t alias, isa8888_backend *sb) {
    char ports[64];
    std::string values;
    const unsigned rate = (unsigned)section->Get_int("ddma rate");
    isa8888_config_defaults(&isagus.cfg, ISA8888_CARD_GUS);
    isagus.cfg.base = isa8888_net_port(section, "gus base", 0x240);
    isagus.cfg.irq = section->Get_int("gus irq");
    isagus.cfg.dma = section->Get_int("gus dma");
    isagus.cfg.ddma_rate = rate;
    isagus.cfg.gus_upload_ddma = 1;
    isagus.cfg.gus_async = 0;      /* one thread for both cards */
    isagus.cfg.gus_rule6_read = 1;
    isagus.cfg.slow_stop_us = 20000; /* as the Sound Blaster's: a slow access stops both cards */
    isagus.cfg.gus_pio_word = isagus.cfg.gus_pio_dword = 0;
    if (isagus.cfg.irq == isa.cfg.irq || isagus.cfg.dma == isa.cfg.dma || (isagus.cfg.dma != 1 && isagus.cfg.dma != 3)) {
        LOG_MSG("ISA8888: gus = true: the GUS (IRQ %d, DMA %d) and the Sound Blaster (IRQ %d, DMA %d) need an IRQ and a DMA channel (1 or 3) each. No GUS.",
                isagus.cfg.irq, isagus.cfg.dma, isa.cfg.irq, isa.cfg.dma);
        return false;
    }
    if (!isa.cfg.sb_ring) {
        LOG_MSG("ISA8888: gus = true needs sb ring = true. No GUS.");
        return false;
    }
    const unsigned b = isagus.cfg.base;
    sprintf(ports, "%x-%x,%x-%x", b, b + 0xFu, b + 0x100u, b + 0x107u);
    if (isa8888_config_parse_ports(&isagus.cfg, ports, alias) != 0) {
        LOG_MSG("ISA8888: bad gus base %03X. No GUS.", b);
        return false;
    }
    if (isa.sim) {
        char err[200] = "";
        isa8888_fdc_sim_opts so;
        memset(&so, 0, sizeof(so));
        const std::vector<uint8_t> blank(368640, 0);
        so.data = blank.data();
        so.data_len = (uint32_t)blank.size();
        so.gus_base = (uint16_t)(alias + b);
        so.real_time = 1;
        if (isa8888_fdc_sim_open(&isagus.simc.gus, &so, err, sizeof(err)) != 0) {
            LOG_MSG("ISA8888: %s", err);
            return false;
        }
        isagus.simc.sb = isa.be;
        isagus.simc.sb_base = (uint16_t)(alias + isa.cfg.base);
        isa8888_pair_sim_open(&isagus.simc, &isa.be);
        isagus.simc.bus = 1;
        isagus.sim = true;
    } else if (!ISA8888_WindowOpen(&isa.be, alias + b, 16, &values) || !ISA8888_WindowOpen(&isa.be, alias + b + 0x100u, 8, &values)) {
        LOG_MSG("ISA8888: the GUS windows %04X and %04X are not open (%s): set all the cards up once this boot (it8888ctl setup). No GUS.",
                (unsigned)(alias + b), (unsigned)(alias + b + 0x100u), values.c_str());
        return false;
    }
    if (isa8888_pair_open(&isagus.pair, &isa.be, (uint16_t)(alias + b), 0, sb, &isagus.be) != 0) {
        LOG_MSG("ISA8888: this driver cannot do two sound cards (no DMA ring). No GUS.");
        return false;
    }
    return true;
}

/* After the Sound Blaster's bridge is up. */
static void isa8888_gus_start(Section_prop *section, const isa8888_host &host) {
    trace_line("creating the GUS bridge");
    isagus.br = isa8888_create(&isagus.cfg, &isagus.be, &host);
    if (isagus.br == NULL) {
        LOG_MSG("ISA8888: could not create the GUS bridge");
        return;
    }
    for (int i = 0; i < isagus.cfg.n_ranges; i++) {
        const isa8888_port_range &r = isagus.cfg.ranges[i];
        const Bitu count = (Bitu)(r.guest_last - r.guest_first) + 1u;
        isagus.rd[i].Install(r.guest_first, isa8888_gus_read, IO_MB, count);
        isagus.wr[i].Install(r.guest_first, isa8888_gus_write, IO_MB, count);
        LOG_MSG("ISA8888: guest ports %03X-%03X -> real %04X-%04X", r.guest_first, r.guest_last, r.host_first, (unsigned)(r.host_first + count - 1));
    }
    isagus.dma_hooked = false;
    isa8888_gus_hook_dma();
    isagus.irq_poll_us = section->Get_int("gus irq poll us");
    if (isagus.irq_poll_us > 0 && isagus.irq_poll_us < 50) isagus.irq_poll_us = 50;
    if (isagus.irq_poll_us > 0) PIC_AddEvent(isa8888_gus_poll_event, (double)isagus.irq_poll_us / 1000.0);
    LOG_MSG("ISA8888: GUS at %03Xh, IRQ %d, DMA %d next to the Sound Blaster: uploads by DMA until the Sound Blaster plays, by port writes after that",
            (unsigned)isagus.cfg.base, isagus.cfg.irq, isagus.cfg.dma);
}

static void isa8888_start(Section *sec) {
    Section_prop *section = static_cast<Section_prop *>(sec);
    if (!section->Get_bool("enabled")) return;

    std::string card = section->Get_string("card");
    /* which ISA8888 each part uses (empty: IT8888_CARD, or the only one) */
    const std::string slot = section->Get_string("slot"), fdc_slot = section->Get_string("fdc slot");
    if (card == "fdc") {
        /* a floppy drive, not a passthrough card: no bridge, no guest ports */
        ISA8888_FDC_Start(section, fdc_slot.empty() ? slot.c_str() : fdc_slot.c_str());
        return;
    }
    int kind = ISA8888_CARD_GENERIC; /* also picomem: ports and memory, the rest is in the glue */
    if (card == "gus") kind = ISA8888_CARD_GUS;
    else if (card == "sb") kind = ISA8888_CARD_SB;
    else if (card == "ne2k") kind = ISA8888_CARD_NE2K;
    else if (card == "vga") kind = ISA8888_CARD_VGA;
    else if (card != "generic" && card != "picomem") LOG_MSG("ISA8888: unknown card '%s', using generic", card.c_str());
    const bool share = section->Get_bool("floppy") && isa8888_start_floppy_too(section, kind, slot, fdc_slot);
    bool video = section->Get_bool("video");
    if (video && kind != ISA8888_CARD_GUS) {
        if (kind != ISA8888_CARD_VGA) LOG_MSG("ISA8888: video = true needs card = gus (a video card alone: card = vga). DOSBox-X's own video stays.");
        video = false;
    }

    isa8888_config_defaults(&isa.cfg, kind);
    const unsigned base = (unsigned)section->Get_hex("base");
    if (base != 0) isa.cfg.base = (uint16_t)base;
    isa.cfg.irq = section->Get_int("irq");
    isa.cfg.dma = section->Get_int("dma");
    isa.cfg.dma16 = kind == ISA8888_CARD_SB && section->Get_int("dma16") > 0 ? section->Get_int("dma16") : -1;
    isa.cfg.midi_irq = section->Get_int("midi irq");
    if (isa.cfg.midi_irq == 2) isa.cfg.midi_irq = 9; /* the same line on an AT */
    if (isa.cfg.midi_irq < 3 || isa.cfg.midi_irq > 15) isa.cfg.midi_irq = -1;
    if (kind == ISA8888_CARD_NE2K) isa.cfg.dma = -1; /* PIO only */
    if (kind == ISA8888_CARD_VGA) isa.cfg.irq = isa.cfg.dma = -1;
    isapm.on = card == "picomem";
    isapm.irr = isapm.vars = 0;
    isapm.test = isapm.legacy = false;
    isapm.up = -1;
    isapm.raised = 0;
    isapm.irq = isa.cfg.irq;
    if (isapm.on) {
        isa.cfg.irq = isa.cfg.dma = -1;
        if (isapm.irq != 3 && isapm.irq != 5 && isapm.irq != 6 && isapm.irq != 7) {
            LOG_MSG("ISA8888: PicoMEM: irq = %d is not one it can use (3, 5, 6, 7): 7 is used", isapm.irq);
            isapm.irq = 7;
        }
    }
    isa_boot_card = section->Get_bool("boot card");
    isa.cfg.ddma_rate = (uint32_t)section->Get_int("ddma rate");
    {
        const int poll = section->Get_int("status poll ms");
        isa.cfg.status_poll_ticks = poll > 0 ? (uint32_t)poll : 0;
    }
    {
        const std::string nb = section->Get_string("ne2k bus");
        isa.cfg.ne_bus = nb == "8" ? 8 : nb == "16" ? 16 : 0;
    }
    isa.cfg.gus_pass_latches = section->Get_bool("gus pass latches") ? 1 : 0;
    isa.cfg.sb_ring = section->Get_bool("sb ring") ? 1 : 0;
    isa.cfg.sb_irq_time = section->Get_bool("sb irq from card") ? 0 : 1;
    isa.cfg.sb_mixer_restore = section->Get_bool("sb mixer restore") ? 1 : 0;
    isa.cfg.sb_clock_steer = section->Get_bool("sb clock steer") ? 1 : 0;
    isa.cfg.sb_mixer_0e_restore = section->Get_bool("sb mixer 0e restore") ? 1 : 0;
    isa.cfg.sb_lag_us = (uint32_t)section->Get_int("sb lag us");
    isa.cfg.sb_self_ack = section->Get_bool("sb self ack") ? 1 : 0;
    isa.cfg.sb_opl_card_status = section->Get_bool("sb opl status from card") ? 1 : 0;
    isa.cfg.sb_opl_all_writes = section->Get_bool("sb opl all writes") ? 1 : 0;
    isa.cfg.sb_opl_log = (uint32_t)section->Get_int("sb opl log");
    isa.cfg.sb_dsp_log = (uint32_t)section->Get_int("sb dsp log");
    {
        int fm = section->Get_int("sb mixer fm"), vo = section->Get_int("sb mixer voice");
        isa.cfg.sb_mixer_fm = (fm < 0 || fm > 255) ? 0u : (uint32_t)fm + 1u;
        isa.cfg.sb_mixer_voice = (vo < 0 || vo > 255) ? 0u : (uint32_t)vo + 1u;
    }
    isa.cfg.sb_opl_read_after_write = section->Get_bool("sb opl read after write") ? 1 : 0;
    isa.cfg.sb_read_after_write_dma = section->Get_bool("sb read after write during transfer") ? 1 : 0;
    isa.cfg.gus_raw_kick = section->Get_bool("gus raw kick") ? 1 : 0;
    isa.cfg.gus_rule6_read = section->Get_bool("gus read after write") ? 1 : 0;
    isa.cfg.gus_pio_word = section->Get_bool("gus pio word") ? 1 : 0;
    isa.cfg.gus_pio_dword = section->Get_bool("gus pio dword") ? 1 : 0;
    isa.cfg.gus_irq_trace = section->Get_bool("gus irq trace") ? 1 : 0;
    isa.cfg.gus_reg_gap_us = (uint32_t)section->Get_int("gus reg write gap us");
    {
        const int wm = section->Get_int("gus voice watch ms");
        isa.cfg.gus_watch_ms = wm > 0 ? (uint32_t)wm : 0;
    }
    isa.cfg.gus_pio_noskip = section->Get_bool("gus pio skip") ? 0 : 1;
    isa.cfg.gus_pio_verify = section->Get_bool("gus pio verify") ? 1 : 0;
    isa.cfg.gus_upload_ddma = std::string(section->Get_string("gus upload")) == "ddma" ? 1 : 0;
    isa.cfg.gus_batch_off = std::string(section->Get_string("gus batch")) == "off" ? 1 : 0;
    {
        const int pm = section->Get_int("gus dma poll ms");
        const int gm = section->Get_int("gus min dma gap ms");
        const int mu = section->Get_int("gus dma max uploads");
        isa.cfg.dma_poll_ms = pm > 0 ? (uint32_t)pm : 0;
        isa.cfg.gus_async = section->Get_bool("gus upload background") ? 1 : 0;
        isa.cfg.dma_min_gap_ms = gm > 0 ? (uint32_t)gm : 0;
        isa.cfg.dma_max_uploads = mu > 0 ? (uint32_t)mu : 0;
    }
    /* 2026-12-18: alias=auto (default) asks the driver once it is open; a hex value overrides */
    std::string alias_s = section->Get_string("alias");
    const bool alias_auto = alias_s.empty() || alias_s == "auto";
    uint16_t alias = 0x8000;
    {
        std::string tf = section->Get_string("trace file");
        if (!tf.empty()) {
            isa.trace = fopen(tf.c_str(), "w");
            isa.trace_t0 = wall_ms();
            if (isa.trace == NULL)
                LOG_MSG("ISA8888: cannot open trace file '%s'", tf.c_str());
            else {
                trace_line("bridge starting (first column: real ms since start)");
                isa.trace_io = section->Get_bool("trace io");
                if (isa.trace_io) trace_line("trace io: every guest access, IRQ change, and guest CS:IP every 100 ms");
            }
        }
    }

    std::string ports = section->Get_string("ports");
    if (ports.empty()) {
        char tmp[64];
        if (kind == ISA8888_CARD_GUS)
            sprintf(tmp, "%x-%x,%x-%x", isa.cfg.base, isa.cfg.base + 0xF, isa.cfg.base + 0x100, isa.cfg.base + 0x107);
        else if (kind == ISA8888_CARD_SB)
            /* SB only.  AdLib on the card is opt-in: add 388-38b:8220 (the
               PicoGUS SB build's OPL at base+0..3, inside the proven SB
               window).  Never 388 + 8000: the IT8888's DDMA registers. */
            sprintf(tmp, "%x-%x", isa.cfg.base, isa.cfg.base + 0xF);
        else if (kind == ISA8888_CARD_NE2K)
            /* registers 00-0F, data port 10-17, reset port 18-1F */
            sprintf(tmp, "%x-%x", isa.cfg.base, isa.cfg.base + 0x1F);
        else
            tmp[0] = 0; /* vga, picomem: below, they need the alias */
        ports = tmp;
    }
    char err[400];   /* 2026-12-14: room for the busy / abandoned-arm messages */
    isa.sim = std::string(section->Get_string("backend")) == "sim";
    isa.cfg.sb_tap = isa.sim ? 1u : 0u; /* the oracle's reference: bytes as the guest's 8237 passed them */
    if (isa.sim) {
        /* No driver, no hardware: the simulated card in isa8888_backend_sim.c. */
        isa8888_sim_opts so;
        memset(&so, 0, sizeof(so));
        so.ppm = section->Get_int("sim ppm");
        std::string w = section->Get_string("sim wav");
        isa.sim_wav_p = w.empty() ? "" : w + "-played.wav";
        isa.sim_wav_i = w.empty() ? "" : w + "-ideal.wav";
        so.wav_played = isa.sim_wav_p.c_str();
        so.wav_ideal = isa.sim_wav_i.c_str();
        so.oracle = sim_oracle;
        so.on_mismatch = sim_mismatch;
        so.ack_wait = section->Get_bool("sim ack wait") ? 1 : 0;
        so.sb16 = section->Get_bool("sim sb16") ? 1 : 0;
        so.opl_status_low = section->Get_int("sim opl status") + 1;
        isa.stall_ms = (uint32_t)section->Get_int("sim stall ms");
        isa.stall_every_ms = (uint32_t)section->Get_int("sim stall every ms");
        isa8888_vga_sim_opts vo;
        memset(&vo, 0, sizeof(vo));
        const std::string vtype = section->Get_string("sim vga type");
        vo.type = vtype.c_str();
        const std::string vrom = section->Get_string("sim vga bios"), vdump = section->Get_string("sim vga dump");
        vo.rom = vrom.c_str();
        vo.dump = vdump.c_str();
        vo.full_decode = section->Get_bool("sim vga 16 bit decode") ? 1 : 0;
        isa8888_picomem_sim_opts po;
        memset(&po, 0, sizeof(po));
        const std::string prom = section->Get_string("sim picomem bios"), pflop = section->Get_string("sim picomem floppy");
        po.rom = prom.c_str();
        po.floppy = pflop.c_str();
        const std::string pcfg = section->Get_string("sim picomem config");
        po.config = pcfg.c_str();
        /* the sim's alias is 8000h unless set */
        const unsigned long sim_alias = alias_auto ? 0x8000ul : strtoul(alias_s.c_str(), NULL, 16);
        if (kind == ISA8888_CARD_GUS ? !isa8888_sim_cards_open(section, (uint16_t)(sim_alias + isa.cfg.base), video ? &vo : NULL) :
            isapm.on ? isa8888_picomem_sim_open(&isa.be, &po) != 0 : kind == ISA8888_CARD_VGA ? isa8888_vga_sim_open(&isa.be, &vo) != 0 :
            kind != ISA8888_CARD_SB || isa8888_sim_open(&isa.be, &so) != 0) {
            LOG_MSG("ISA8888: backend=sim is for card=gus, sb, vga and picomem only. Bridge not started.");
            return;
        }
        isa.backend_open = true;
        trace_line("SIMULATED card (backend=sim): the it8888vdma driver is not opened");
        LOG_MSG("ISA8888: SIMULATED card (backend=sim, %d ppm): no driver, no hardware", so.ppm);
    } else {
#ifdef ISA8888_NO_DRIVER
    LOG_MSG("ISA8888: this is the simulator-only build (no driver code): only backend=sim works. Bridge not started.");
    return;
#endif
    trace_line(kind == ISA8888_CARD_NE2K ? "opening the it8888vdma driver (NE2000: no config cycles)" : "opening the it8888vdma driver");
    if (isa8888_win32_open_named(&isa.be, slot.c_str(), kind == ISA8888_CARD_NE2K, err, sizeof(err)) != 0) {
        LOG_MSG("ISA8888: %s. Bridge not started.", err);
        if (share) ISA8888_FDC_Refuse(err);
        return;
    }
    isa.backend_open = true;
    {
        char ver[160];
        if (isa8888_win32_driver_version(&isa.be, ver, sizeof(ver)) == 0)
            LOG_MSG("ISA8888: %s", ver);
    }
    }

    /* The alias block: from the driver (auto) or the setting.  Ports are mapped
       only now, after the driver is open, so auto sees what init picked. */
    {
        bool ok = true;
        if (!alias_auto) {
            char *end = NULL;
            const unsigned long v = strtoul(alias_s.c_str(), &end, 16);
            ok = end && *end == 0 && ISA8888_ALIAS_VALID(v);
            if (ok) alias = (uint16_t)v;
            else LOG_MSG("ISA8888: alias=%s is not a valid alias block (hex, 1000-F000 in 4K steps, or auto). Bridge not started.", alias_s.c_str());
        } else if (!isa.sim) {
            ok = isa8888_win32_alias(&isa.be, &alias) == 0 && ISA8888_ALIAS_VALID(alias);
            if (!ok) LOG_MSG("ISA8888: alias=auto: could not ask the driver for its alias block. Set alias=<hex>. Bridge not started.");
        }
        if (ok && isapm.on && ports.empty()) {
            /* its commands and EMS registers (2A8h), 400h higher in the setup's window (core setup.h), and its network card */
            char tmp[40];
            sprintf(tmp, "2a0-2af:%x,300-31f", (unsigned)alias + 0x6A0u);
            ports = tmp;
        }
        if (ok && kind == ISA8888_CARD_VGA && ports.empty()) ports = isa8888_vga_ports(alias);
        if (ok && isa8888_config_parse_ports(&isa.cfg, ports.c_str(), alias) != 0) ok = false;
        if (ok && isa.cfg.n_ranges == 0) ok = false;
        if (!ok) {
            LOG_MSG("ISA8888: bad or empty port list '%s' (alias %04X), bridge not started", ports.c_str(), (unsigned)alias);
            if (isa.backend_open) {
                if (isasim.on) {
                    isa8888_fdc_sim_close(&isasim.cards);
                    if (isasim.video.ctx) isa8888_vga_sim_close(&isasim.video);
                    isasim.on = false;
                }
                else if (isa.sim && isapm.on) isa8888_picomem_sim_close(&isa.be);
                else if (isa.sim && kind == ISA8888_CARD_VGA) isa8888_vga_sim_close(&isa.be);
                else if (isa.sim) isa8888_sim_close(&isa.be);
                else isa8888_win32_close(&isa.be);
                isa.backend_open = false;
            }
            if (isa.trace) { trace_line("bridge stopped"); fclose(isa.trace); isa.trace = NULL; }
            return;
        }
        char msg[96];
        sprintf(msg, "alias block %04X-%04X (%s)", (unsigned)alias, (unsigned)alias + 0xFFFu, alias_auto && !isa.sim ? "from the driver" : "from the setting");
        trace_line(msg);
        LOG_MSG("ISA8888: %s", msg);
    }

    /* SB: only on the window layout proven on 2026-12-12 (dev_sb_setup.ps1):
       cfg58 E4000220 (power-on), cfg5C E3008340, cfg60 E4008220.  With 8220h
       in cfg58 and the power-on 5C/60 left enabled, one DSP read was followed
       by config completion timeouts, and the PC froze twice. */
    /* SB: every real port must be inside the proven SB window 8220-822F
       (cfg60).  The AdLib ports go there too: "388-38b:8220" (the PicoGUS SB
       build decodes OPL at its base +0..3).  The old default 388-38b:8788
       needs a window that has never been probed (2026-12-13). */
    bool sb_cd = false;
    if (kind == ISA8888_CARD_SB) {
        for (int i = 0; i < isa.cfg.n_ranges; ++i) {
            const isa8888_port_range &r = isa.cfg.ranges[i];
            const unsigned lo = r.host_first, hi = lo + (unsigned)(r.guest_last - r.guest_first);
            /* 2026-12-27: the PicoGUS's CD-ROM drive, in the same window since the one setup per boot */
            if (r.guest_first == 0x250 && lo == alias + 0x250u && hi <= alias + 0x253u) { sb_cd = true; continue; }
            if (lo < alias + 0x220u || hi > alias + 0x22Fu) {
                LOG_MSG("ISA8888: ports %03X-%03X map to real %04X-%04X, outside the proven SB window %04X-%04X. "
                        "For AdLib use 388-38b:%04x. Bridge not started.", r.guest_first, r.guest_last, lo, hi,
                        (unsigned)alias + 0x220u, (unsigned)alias + 0x22Fu, (unsigned)alias + 0x220u);
                if (isa.backend_open) {
                    if (isa.sim) isa8888_sim_close(&isa.be); else isa8888_win32_close(&isa.be);
                    isa.backend_open = false;
                }
                if (isa.trace) { trace_line("SB: port range outside 8220-822F, bridge not started"); trace_line("bridge stopped"); fclose(isa.trace); isa.trace = NULL; }
                return;
            }
        }
    }
    if (kind == ISA8888_CARD_SB && !isa.sim) {
        uint32_t c58 = 0, c5c = 0, c60 = 0;
        trace_line("SB: reading the IT8888 I/O windows (cfg58, 5C, 60)");
        const bool rd = isa8888_win32_cfg_read(&isa.be, 0x58, &c58) == 0 &&
                        isa8888_win32_cfg_read(&isa.be, 0x5C, &c5c) == 0 &&
                        isa8888_win32_cfg_read(&isa.be, 0x60, &c60) == 0;
        char msg[200];
        sprintf(msg, "SB: cfg58=%08X cfg5C=%08X cfg60=%08X", (unsigned)c58, (unsigned)c5c, (unsigned)c60);
        trace_line(msg);
        /* 2026-12-17: the DEVSEL speed (bits 30:29) is not part of the layout.  Behind an
           ASM1083 the driver writes fast windows as slow (A3008340, A4008220); medium also
           works there.  Speed 0 (subtractive) is not a positive window: refused. */
        /* 2026-12-18: the windows sit in the alias block (8000h unless init moved it).
           The window values and the match: core it8888_cfg (isa8888_cfg_pos_*). */
        /* 2026-12-24: `it8888ctl setup` opens both ranges in larger windows for the other
           cards too, still in cfg5C and cfg60 with cfg58 as it was. */
        const uint16_t b5c = (uint16_t)(alias + 0x340u), b60 = (uint16_t)(alias + 0x220u);
        if (!rd || c58 == 0xFFFFFFFFu || !isa8888_cfg_pos_covers(c5c, b5c, 8) || !isa8888_cfg_pos_covers(c60, b60, sb_cd ? 0x34 : 16) ||
            ((c58 & ISA8888_POS_IO_ENABLE) && (c58 & ~ISA8888_POS_IO_SPEED_MASK) == isa8888_cfg_pos_decode(b60, 4, 0, 0))) {
            LOG_MSG("ISA8888: %s is not the proven SB layout (cfg5C E3008340, cfg60 E4008220, larger windows with these ports or their slow forms, 8220h not in cfg58). "
                    "Run dev_sb_setup.ps1 once after a full power-on. Bridge not started: no SB in this session.%s", msg + 4,
                    sb_cd ? " The CD-ROM drive (250-253) needs the larger windows of it8888ctl setup." : "");
            trace_line("SB: window layout refused, bridge not started");
            isa8888_win32_close(&isa.be);
            isa.backend_open = false;
            if (isa.trace) { trace_line("bridge stopped"); fclose(isa.trace); isa.trace = NULL; }
            return;
        }
        /* Rule 6: after a card write, the backend reads base+0Ch (DSP
           write-buffer status) before any config or DDMA-window IOCTL. */
        for (int i = 0; i < isa.cfg.n_ranges; ++i) {
            const isa8888_port_range &r = isa.cfg.ranges[i];
            const unsigned gp = (unsigned)isa.cfg.base + 0x0Cu;
            if (gp >= r.guest_first && gp <= r.guest_last) {
                isa8888_win32_set_guard(&isa.be, (uint16_t)(r.host_first + (gp - r.guest_first)));
                sprintf(msg, "SB: rule 6 guard read port %04X", (unsigned)(r.host_first + (gp - r.guest_first)));
                trace_line(msg);
            }
        }
        /* 2026-12-14: the session ring keeps the proven arm path unless asked. */
        if (section->Get_bool("sb arm via driver")) {
            isa8888_win32_set_ring_via_driver(&isa.be, 1);
            LOG_MSG("ISA8888: sb arm via driver = true: the session ring uses the driver's auto-init flag if the driver has it (UNPROVEN on the card)");
            trace_line("SB: sb arm via driver = true (unproven driver auto-init path)");
        }
    }

    /* NE2000 (2026-12-14): no IT8888 config cycle at all, not even a read of
       cfg64: the first config cycle after NE2000 port I/O froze the whole PC
       twice (GET_INFO at this open, after the PROM/ARP tests).  The window
       (cfg64 = E5008300) is checked by dev_ne2k.ps1 through the boot marker
       dev_ne2k_prom.ps1 writes.  Ports: one 32-port range at the card base. */
    if (kind == ISA8888_CARD_NE2K && !isa.sim) {
        if (isa.cfg.n_ranges != 1 ||
            (unsigned)(isa.cfg.ranges[0].guest_last - isa.cfg.ranges[0].guest_first) != 0x1Fu ||
            isa.cfg.ranges[0].guest_first != (uint16_t)isa.cfg.base) {
            LOG_MSG("ISA8888: NE2000: the ports must be one 32-port range at the card base (leave 'ports' empty). Bridge not started.");
            isa8888_win32_close(&isa.be);
            isa.backend_open = false;
            if (isa.trace) { trace_line("NE2000: port range refused, bridge not started"); trace_line("bridge stopped"); fclose(isa.trace); isa.trace = NULL; }
            return;
        }
        trace_line("NE2000: driver open, no config cycle (window checked by the launcher's boot marker)");
    }

    std::string vga_why;
    const char *const vga_setup = "software\\testbed\\card_memory.ps1 -Vga";
    if (kind == ISA8888_CARD_VGA) isavga.be = isa.be;
    if (kind == ISA8888_CARD_VGA && (!isa8888_vga_windows(alias, vga_setup, vga_why) ||
                                     !isa8888_vga_start(alias, section->Get_bool("bios copy"), vga_setup, vga_why))) {
        LOG_MSG("ISA8888: VGA card not used: %s. DOSBox-X's own video stays.", vga_why.c_str());
        trace_line("VGA: not used, DOSBox-X's own video stays");
        isa8888_stop();
        return;
    }

    isa8888_host host;
    memset(&host, 0, sizeof(host));
    host.raise_irq = host_raise_irq;
    host.lower_irq = host_lower_irq;
    host.dma_get = host_dma_get;
    host.dma_set = host_dma_set;
    host.mem_read = host_mem_read;
    host.log = host_log;
    host.job_start = host_job_start;
    host.job_done = host_job_done;
    host.guest_us = host_guest_us; /* the joystick's timing */
    if (kind == ISA8888_CARD_GUS && isa.cfg.gus_async && isa.cfg.gus_upload_ddma && isa.cfg.dma >= 0) upl_start();

    isa8888_backend be = isa.be;
    /* the config reads come before the floppy can start */
    if (video && !isa8888_vga_windows(alias, "dev_gus_doom.ps1 -Video", vga_why)) {
        LOG_MSG("ISA8888: video card not used: %s. DOSBox-X's own video stays.", vga_why.c_str());
        video = false;
    }
    bool gfx = *section->Get_string("gfx ports") != 0;
    if (gfx && kind != ISA8888_CARD_GUS) {
        LOG_MSG("ISA8888: gfx ports is for card = gus: a PicoGFX next to the PicoGUS (alone: card = generic). Not used.");
        gfx = false;
    }
    if (gfx) gfx = isa8888_gfx_check(section, alias);
    const bool shared = (share || video || gfx) && isa8888_share_start(section, &be, alias, share);
    gfx = gfx && shared;
    if (gfx) isa8888_share_gfx(isa.share, &isagfx.be);
    bool two_sound = section->Get_bool("gus");
    if (two_sound && kind != ISA8888_CARD_SB) {
        LOG_MSG("ISA8888: gus = true is for card = sb: a GUS next to the Sound Blaster. Not used.");
        two_sound = false;
    }
    if (two_sound) two_sound = isa8888_gus_open(section, alias, &be);
    /* Doom writes a busy piece of music to the GUS for 20 ms and more at a time and
       mixes its effects late then: give them a reserve. */
    if (two_sound) {
        if (isa.cfg.sb_lag_us == 0)
            isa.cfg.sb_lag_us = 46500; /* 4 of Doom's blocks */
        isa.cfg.sb_hold = 1;
    }
    const int guest_irq = isa.cfg.irq;
    bool hw_irq = section->Get_bool("hardware irq");
    const bool wired = kind == ISA8888_CARD_GUS;
    if (hw_irq && (isa.sim || isapm.on || (!wired && kind != ISA8888_CARD_NE2K && kind != ISA8888_CARD_GENERIC))) {
        LOG_MSG("ISA8888: hardware irq is for card = gus (also with net and floppy), ne2k or generic: not used");
        hw_irq = false;
    }
    if (hw_irq) hw_irq = isa8888_irq_open(guest_irq, wired);
    if (hw_irq && !wired) isa.cfg.irq = -1; /* the bridge keeps out of it */
    trace_line("creating the bridge (allocates the DMA buffer if DMA is on)");
    isa.br = isa8888_create(&isa.cfg, &be, &host);
    if (isa.br == NULL) {
        LOG_MSG("ISA8888: could not create the bridge");
        upl_stop();
        isa8888_stop();
        return;
    }

    /* Byte handlers: DOSBox-X splits word I/O into two byte accesses, low
       port first, which is what the 8-bit cards expect.  NE2000: byte and
       word handlers, so the data port gets real 16-bit cycles (rep insw);
       the bridge splits a word access to any other port itself. */
    const std::string screen_is = section->Get_string("screen");
    const bool screen = !screen_is.empty();
    const Bitu iomask = kind == ISA8888_CARD_NE2K ? (IO_MB | IO_MW) : IO_MB;
    for (int i = 0; i < isa.cfg.n_ranges; i++) {
        const isa8888_port_range &r = isa.cfg.ranges[i];
        const Bitu count = (Bitu)(r.guest_last - r.guest_first) + 1u;
        if (kind != ISA8888_CARD_VGA && (!screen || kind != ISA8888_CARD_GENERIC)) { /* vga: when its BIOS starts; screen: not for the guest */
            isa.rd[i].Install(r.guest_first, isa8888_port_read, iomask, count);
            isa.wr[i].Install(r.guest_first, isa8888_port_write, iomask, count);
        }
        LOG_MSG("ISA8888: guest ports %03X-%03X -> real %04X-%04X",
                r.guest_first, r.guest_last, r.host_first, (unsigned)(r.host_first + count - 1));
    }
    if (screen) {
        if (gfx) isa8888_picogfx_start(&isagfx.be, isagfx.cfg.ranges[0].host_first, screen_is == "record", section->Get_string("screen file"),
                                       section->Get_string("screen try"));
        else if (kind != ISA8888_CARD_GENERIC || isa.cfg.ranges[0].guest_last - isa.cfg.ranges[0].guest_first != 15)
            LOG_MSG("ISA8888: screen = picogfx not used: it takes card = generic with its 16 ports, such as 2a0-2af:86a0, or card = gus with gfx ports");
        else isa8888_picogfx_start(&isa.be, isa.cfg.ranges[0].host_first, screen_is == "record", section->Get_string("screen file"),
                                   section->Get_string("screen try"));
    }
    if (gfx && !screen) gfx = isa8888_gfx_start(host);
    const std::string wide = section->Get_string("wide ports");
    if (!wide.empty() && !screen) {
        unsigned a = 0, b = 0;
        char tail = 0;
        if ((kind != ISA8888_CARD_GENERIC && !gfx) || sscanf(wide.c_str(), "%x-%x%c", &a, &b, &tail) != 2 || b <= a || b > 0xFFFFu ||
            !isa8888_owns_port(wide_br(), (uint16_t)a) || !isa8888_owns_port(wide_br(), (uint16_t)b)) {
            LOG_MSG("ISA8888: wide ports = %s not used: it takes one range inside ports with card = generic, or inside gfx ports with card = gus", wide.c_str());
        } else {
            isa.wide_last = b;
            isa.wide.Install(a, isa8888_wide_write, IO_MW | IO_MD, b - a + 1u);
            if (b - a >= 7u && (b & 3u) == 3u && wide_be().port_write32 && (gfx || (isa.cfg.irq < 0 && isa.cfg.dma < 0 && !isa8888_owns_port(isa.br, 0x330) && !hw_irq && !shared && !two_sound))) {
                isa.ahead_rd[0].Install(b - 1u, isa8888_ahead_ask, IO_MW, 1);
                isa.ahead_rd[1].Install(b - 3u, isa8888_ahead_ask, IO_MD, 1);
            }
            LOG_MSG("ISA8888: guest ports %03X-%03X take 16-bit and 32-bit writes in one access%s", a, b,
                    wide_be().port_batch ? ", many to a driver call" : "");
        }
    }
    if (kind == ISA8888_CARD_VGA && isavga.no_bios) isa8888_vga_take();
    isa.dead_reported = false;
    if (!isa8888_atexit_added) {
        atexit(isa8888_atexit);
        isa8888_atexit_added = true;
    }
    isa8888_hook_dma();
    TIMER_AddTickHandler(isa8888_tick_handler);
    isa.tick_added = true;
    isa.irq_poll_us = kind == ISA8888_CARD_GUS ? section->Get_int("gus irq poll us") :
                      kind == ISA8888_CARD_NE2K ? section->Get_int("ne2k irq poll us") : 0;
    if (isa.irq_poll_us > 0 && isa.irq_poll_us < 50) isa.irq_poll_us = 50;
    if (hw_irq && !wired) {
        isa.irq_poll_us = 0;
        (void)isa8888_irq_run();
    }
    if (isa.irq_poll_us > 0 && !hw_irq) {
        isa8888_poll_start();
        LOG_MSG("ISA8888: %s IRQ status also polled every %d us", kind == ISA8888_CARD_NE2K ? "NE2000" : "GUS", isa.irq_poll_us);
    }
    if (two_sound) isa8888_gus_start(section, host);
    if (section->Get_bool("net")) {
        if (shared) isa8888_net_start(section, alias, host);
        else LOG_MSG("ISA8888: net = true needs card=gus with floppy = true, video = true or gfx ports, and all of them on one ISA8888. No network card.");
    }
    if (hw_irq && wired) { /* all the bridges are there now */
        if (!isa8888_irq_run()) {
            isa8888_poll_start();
            isa8888_net_poll_start();
        }
    } else isa8888_net_poll_start();
    if (video && shared) isa8888_video_start(section, alias, host);
    if (kind != ISA8888_CARD_VGA && !video) isa8888_mem_start(section, kind, shared);
    else if (*section->Get_string("memory")) LOG_MSG("ISA8888: memory = is not used with a video card: its memory and BIOS are always A0000-C7FFF");
    if (isapm.on) LOG_MSG("ISA8888: PicoMEM at 2A0h, IRQ %d%s", isapm.irq, isapm.irr && isamem.on ? "" : " (not in use)");
    else LOG_MSG("ISA8888: %s card at %03Xh, IRQ %d, DMA %d%s", card.c_str(), isa.cfg.base, guest_irq, isa.cfg.dma,
            kind == ISA8888_CARD_GUS && isa.cfg.dma >= 0 ? (isa8888_gus_uploads_ddma(isa.br) ?
            (isa.cfg.gus_rule6_read ? ", uploads by DDMA, read of base+6 after a card write before each arm (gus read after write)" : ", uploads by DDMA") :
            ", uploads by PIO") : kind == ISA8888_CARD_SB && isa.cfg.dma >= 0 ? (isa.cfg.sb_ring ?
            (isa.be.ddma_arm_ring ? ", session ring (armed once, after the first 40h)" : ", sb ring asked but this driver cannot: segments") :
            ", auto-init in segments") : "");
}

static void ISA8888_ShutDown(Section * /*sec*/) { isa8888_stop(); }



static void ISA8888_OnReset(Section * /*sec*/) {
    isa8888_stop();
    isa8888_start(control->GetSection("isa8888"));
}

void ISA8888_Init() {
    LOG(LOG_MISC, LOG_DEBUG)("Initializing ISA8888 passthrough");
    AddExitFunction(AddExitFunctionFuncPair(ISA8888_ShutDown), true);
    AddVMEventFunction(VM_EVENT_RESET, AddVMEventFunctionFuncPair(ISA8888_OnReset));
    AddVMEventFunction(VM_EVENT_DOS_INIT_SHELL_READY, AddVMEventFunctionFuncPair(ISA8888_FDC_ShellReady));
}

/* Called from DOSBOX_SetupConfigSections(). */
void ISA8888_AddConfigSection(void) {
    Section_prop *secprop = control->AddSection_prop("isa8888", &Null_Init, false);
    Prop_bool *Pbool;
    Prop_string *Pstring;
    Prop_hex *Phex;
    Prop_int *Pint;

    Pbool = secprop->Add_bool("enabled", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("Pass a real ISA card behind the ISA8888 (IT8888) bridge through to the guest.\n"
                    "Needs Windows and the it8888vdma driver. Turn off the emulated device that\n"
                    "uses the same ports (sbtype=none, gus=false, oplmode=none).");

    const char *cards[] = { "generic", "gus", "sb", "ne2k", "vga", "picomem", "fdc", 0 };
    Pstring = secprop->Add_string("card", Property::Changeable::OnlyAtStart, "generic");
    Pstring->Set_values(cards);
    Pstring->Set_help("What the card is:\n"
                      "  generic  port I/O only (AdLib/OPL, MPU-401 output, card setup tools)\n"
                      "  gus      Gravis Ultrasound / PicoGUS in GUS mode: ports, IRQ, DMA sample upload\n"
                      "  sb       Sound Blaster / PicoGUS in SB mode: ports, IRQ, 8-bit DMA playback\n"
                      "  ne2k     NE2000 Ethernet card: ports (16-bit data port), IRQ from the polled ISR;\n"
                      "           set [ne2000] ne2000=false, base=300, irq=3 (the packet driver's IRQ)\n"
                      "  vga      a video card with its own monitor. CGA, Hercules, MDA and Tandy cards have no BIOS: set\n"
                      "           machine to match. A VGA or EGA card (machine=cga): its BIOS runs at start and the picture is on that\n"
                      "           monitor; the DOSBox-X window takes the keyboard. Needs umb=false,\n"
                      "           ems=false and private area in umb=false in [dos] (card_memory.ps1 -Vga first)\n"
                      "  picomem  a PicoMEM: its BIOS and RAM at D0000-EFFFF, ports 2A0-2AF and 300-31F and its interrupt.\n"
                      "           Its disks need boot card=true. Needs umb=false and ems=false in [dos]\n"
                      "           (card_memory.ps1 -PicoMem first)\n"
                      "  fdc      the floppy drive on the card's FDC (87F0h) as a read-only A:, read sector\n"
                      "           by sector from the real disk (see the fdc ... settings; ISAFLOP.COM on Z:)");

    Pstring = secprop->Add_string("slot", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("Which ISA8888 the card is behind, when the PC has several: its number, its PCIe root\n"
                      "port (28.3) or its bridge (asm1083, it8893), as `it8888ctl cards` lists them.\n"
                      "Empty = the environment variable IT8888_CARD, or the only ISA8888.");

    Pbool = secprop->Add_bool("floppy", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("With a card other than fdc: also the real floppy drive as A:, from a floppy controller\n"
                    "behind the ISA8888 that fdc slot names: a second one or, with card=gus, the card's own\n"
                    "(both on one backplane). The fdc ... settings apply.");

    Pbool = secprop->Add_bool("net", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("With card=gus and the floppy or a video card on one ISA8888: also an NE2000 network\n"
                    "card on the same backplane. Its IT8888 window must be set up (dev_gus_doom.ps1 -Net does it).");
    Pbool = secprop->Add_bool("gus", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("With card=sb: also a Gravis Ultrasound (or a PicoGUS in GUS mode) on the same ISA8888, so a game can\n"
                    "use both. Each needs its own IRQ and DMA channel; it8888ctl setup gives them out.");
    Phex = secprop->Add_hex("gus base", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("gus = true: the GUS's base port (0 = 240).");
    Pint = secprop->Add_int("gus irq", Property::Changeable::OnlyAtStart, 5);
    Pint->Set_help("gus = true: the GUS's IRQ (not the one in irq).");
    Pint = secprop->Add_int("gus dma", Property::Changeable::OnlyAtStart, 1);
    Pint->Set_help("gus = true: the GUS's DMA channel, 1 or 3 (not the one in dma).");
    Pbool = secprop->Add_bool("video", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("With card=gus: also a video card on the same ISA8888 (a backplane), as with card=vga: the\n"
                    "picture is on its own monitor. Needs machine=cga for a VGA, EGA or CGA card (else hercules,\n"
                    "mda or tandy), and umb=false, ems=false and private area in umb=false in [dos]. Its windows\n"
                    "must be set up (dev_gus_doom.ps1 -Video does it).");
    Phex = secprop->Add_hex("net base", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("net = true: the network card's base port (0 = 300).");
    Pint = secprop->Add_int("net irq", Property::Changeable::OnlyAtStart, 3);
    Pint->Set_help("net = true: the IRQ the guest sees for the network card (not the one in irq).");

    Phex = secprop->Add_hex("base", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("Base port the guest uses for the card (0 = 240 for gus, 220 for sb, 300 for ne2k).");

    Pint = secprop->Add_int("irq", Property::Changeable::OnlyAtStart, 5);
    Pint->Set_help("IRQ raised in the guest for the card (-1 = none).");

    Pint = secprop->Add_int("dma", Property::Changeable::OnlyAtStart, 1);
    Pint->Set_help("8-bit DMA channel the card is jumpered/configured for: 1 or 3 (-1 = no DMA).\n"
                   "Only a channel the card really drives may be used.");

    Pint = secprop->Add_int("dma16", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("card=sb, a Sound Blaster 16: 5 = a game may play 16-bit sound over DMA 5 (SET BLASTER=... H5).\n"
                   "The card then uses its own DMA 5 when its mixer takes it (CT2230) and it sits in a 16-bit slot;\n"
                   "a card that cannot plays it over its 8-bit channel. 0 = off: 16-bit sound over dma (H1).");

    Pstring = secprop->Add_string("ports", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("Guest ports to pass through, hex, e.g. 220-22f,388-38b:8220.\n"
                      "Each range goes to guest port + alias, or to the real port given after ':'\n"
                      "(388-38b:8220 sends AdLib 388h-38Bh to real 8220h-8223h, the PicoGUS SB build's\n"
                      "OPL at its base+0..3). Real ports 8380-83FF are reserved for the IT8888's own\n"
                      "DDMA registers; a range that lands there is refused. In SB mode every real port\n"
                      "must be inside the proven window 8220-822F.\n"
                      "Empty = the usual ports for the card type (gus: base-base+f,base+100-base+107;\n"
                      "sb: base-base+f, no AdLib: DOSBox-X's own OPL keeps 388h).");

    Pstring = secprop->Add_string("wide ports", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("card = generic: one range inside 'ports' (or 'gfx ports'), hex, e.g. 2a8-2af, where a 16-bit or 32-bit write goes\n"
                      "to the bus as one access. The IT8888 makes byte cycles of it for an 8-bit card, lowest port\n"
                      "first, so it is only for a card where all these ports take the next byte of the same data, such\n"
                      "as PicoGFX. Two or four bytes then cost little more than one, and writes in a row go to the driver\n"
                      "together. Empty = byte by byte.");

    Pstring = secprop->Add_string("gfx ports", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("card = gus: the 16 ports of a PicoGFX on the same ISA8888 (a backplane), hex, 2a0-2af:86a0. With\n"
                      "screen = picogfx it shows the game while the PicoGUS plays its sound; without, programs use it\n"
                      "themselves (set wide ports too). Pictures wait for the sound card. Empty = none.");

    const char *screens[] = { "", "picogfx", "record", 0 };
    Pstring = secprop->Add_string("screen", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_values(screens);
    Pstring->Set_help("picogfx: card = generic, or gfx ports, is a PicoGFX (PicoGUS firmware build 8, Pico Plus 2 v0.8), and\n"
                      "whatever the DOS program shows is on its monitor too, in 256 colors at 320 pixels a line. The\n"
                      "guest does not see the card's ports then. record: only keep the pictures in screen file, the\n"
                      "card is not used. Empty = off.");

    Pstring = secprop->Add_string("screen file", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("With screen: keep the packed pictures in this file (up to 64 MB), and their times in the same\n"
                      "name with .txt. On the disk before the card is used, so slower. Empty = off.");

    Pstring = secprop->Add_string("screen try", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("To search for a fault. single: bytes go to the PicoGFX one driver call each. gap: 50 us of rest\n"
                      "after each list of writes. pin: the sender and the emulator on processor cores of their own.\n"
                      "packed: as for a Pico Plus 2 with firmware v0.8, more bytes. More than one: single+gap.");

    Pstring = secprop->Add_string("memory", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("Memory on the card, at the same address in the guest, e.g. d0000-d3fff (a PicoMEM's BIOS and\n"
                      "RAM). Whole 4 KB pages inside C8000-EFFFF. A card BIOS there runs when DOSBox-X starts, as on\n"
                      "a PC. Needs card=generic or picomem (or the shared gus and floppy), umb=false and ems=false in [dos],\n"
                      "and it8888ctl mem-open once per boot. Empty = none.");

    Pbool = secprop->Add_bool("bios copy", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("memory=: read a card's BIOS once and run it from the copy, as a PC does with shadow RAM. Much\n"
                    "faster. false = every byte comes from the card, for a BIOS with registers in its own area.");
    Pbool = secprop->Add_bool("boot card", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("Boot the guest from the card's BIOS (a PicoMEM's disk images, for example) instead of starting\n"
                    "DOSBox-X's own DOS. The [autoexec] section does not run then.");
    Pstring = secprop->Add_string("alias", Property::Changeable::OnlyAtStart, "auto");
    Pstring->Set_help("Added to a guest port to get the real port: the high alias block the bridges\n"
                      "forward to the IT8888. auto (default) = ask the driver, which it8888ctl init\n"
                      "set from the slot's root bus (8000 on most PCs, A000 on some servers).\n"
                      "A hex value (1000-F000, 4K steps) overrides it. backend=sim: auto = 8000.");

    Pint = secprop->Add_int("ddma rate", Property::Changeable::OnlyAtStart, 120000);
    Pint->Set_help("DDMA throughput in bytes per second used to time GUS uploads. The bridge stays\n"
                   "off the ISA bus until an upload would end at this rate, then polls for TC every\n"
                   "10 ms. Keep it at or above the real rate (110-120 KB/s measured).");

    Pbool = secprop->Add_bool("sb arm via driver", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("sb ring: arm the session ring with the driver's 8237 auto-init flag (driver feature 08h)\n"
                    "instead of the proven path (arm masked, one config read, the mode register write with\n"
                    "auto-init added, start). false (default) = the proven path on every driver. true is\n"
                    "for testing once 'sb-step-test 7 mode=autoinit via=driver' has passed on the card.");

    Pbool = secprop->Add_bool("sb ring", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("SB DMA playback by a session ring (default): the IT8888 channel is armed ONCE, right after\n"
                    "the game's first DSP 40h time constant has reached the card (the point every clean hardware\n"
                    "run armed at), as an 8237 auto-init ring over a fixed 32 KB host buffer, and is finished only\n"
                    "when DOSBox-X lets go of the card. No DDMA call in between: the game's single-cycle and\n"
                    "auto-init data is written into the ring ahead of the card. A game that plays without a 40h\n"
                    "first gets the arm at its start command (a 'late arm', logged). Off: the older segments\n"
                    "(finish + arm per segment, behind the rule 6 guard and the finish gate).");
    {
        const char *backends[] = { "driver", "sim", 0 };
        Pstring = secprop->Add_string("backend", Property::Changeable::OnlyAtStart, "driver");
        Pstring->Set_values(backends);
        Pstring->Set_help("driver  the real card through the it8888vdma driver (default)\n"
                          "sim     a simulated SB card (card=sb only): the driver is never opened and no\n"
                          "        port is touched. For testing the bridge with a game, no hardware.\n"
                          "        With card=vga: a simulated VGA card that draws nothing.\n"
                          "        With card=gus: a PicoGUS that takes uploads and plays nothing, a floppy controller with\n"
                          "        fdc image as its disk, and with video=true the simulated video card.\n"
                          "        With card=picomem: a simulated PicoMEM with a floppy image.\n"
                          "        With card=fdc: a simulated FDC and drive holding 'fdc image'.");
    }
    Pstring = secprop->Add_string("sim picomem bios", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=picomem: the PicoMEM's 16 KB BIOS (pm2bios.bin, or one that card_memory.ps1 saved).");
    Pstring = secprop->Add_string("sim picomem config", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=picomem: a file that keeps what its setup saves (made when it does not exist).");
    Pstring = secprop->Add_string("sim picomem floppy", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=picomem: a raw floppy image in its drive A:. What the guest writes is not kept.");
    Pstring = secprop->Add_string("sim vga bios", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=vga: the simulated card's BIOS ROM file (one that card_memory.ps1 saved, for example).");
    Pstring = secprop->Add_string("sim vga type", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=vga: empty = a VGA card with the BIOS above. cga, hercules, mda or tandy = that card, with no BIOS.");
    Pbool = secprop->Add_bool("sim vga 16 bit decode", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("backend=sim, card=vga: a card that decodes all 16 address bits, so it does not answer at 87B0-87DF.");
    Pstring = secprop->Add_string("sim vga dump", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim, card=vga: write the card's registers and video memory to this file at exit. Empty = none.");
    Pint = secprop->Add_int("sb lag us", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("sb ring, auto-init: the card plays the game's data this many us after the game's 8237\n"
                   "position says (at most one block, or half of a DMA buffer of 8 blocks or more; 11520 = one\n"
                   "128-byte block at 11111 Hz; with gus = true 0 means 46500). For games that\n"
                   "refill just ahead of the play position, against the emulator being paused.\n"
                   "0 = none (default).");
    Pint = secprop->Add_int("sb mixer fm", Property::Changeable::OnlyAtStart, -1);
    Pint->Set_help("sb: write the card's mixer register 26h (FM / OPL volume, high nibble left, low right) once,\n"
                   "at the game's first SB access, card idle. -1 = leave it (default). 255 = FFh, the loudest.");
    Pint = secprop->Add_int("sb mixer voice", Property::Changeable::OnlyAtStart, -1);
    Pint->Set_help("sb: the same for mixer register 04h (voice / digital sound volume). -1 = leave it (default).");
    Pint = secprop->Add_int("sb dsp log", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("Card sb: log the game's first N DSP commands (with arguments) and DSP resets, with the session ring's state (0 = none).");
    Pint = secprop->Add_int("sb opl log", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("sb, AdLib on the card: log the first N OPL data writes of the game (register, value, and\n"
                   "whether the bridge skipped it as unchanged). 0 = none (default).");
    Pbool = secprop->Add_bool("sb opl all writes", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("sb, AdLib on the card: send every OPL write as the game makes it. Off (default): skip a data\n"
                    "write of the value the register already holds (timer and test registers always go) and a register\n"
                    "select the card already has. A card write while the SB plays can wedge the IT8888 (2026-12-13).");
    Pbool = secprop->Add_bool("sb opl read after write", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb, AdLib on the card: send each OPL write as select, read of base+0 (OPL status), data, read of\n"
                    "base+0: the pattern that ran 600 000 times during SB DMA with no wedge (2026-12-13). The select is\n"
                    "then sent with every data write; an unchanged data value still skips the whole pair.");
    Pbool = secprop->Add_bool("sb read after write during transfer", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb: follow every other card write made while the card is in a transfer (the game's DSP and mixer\n"
                    "writes, the bridge's stop at exit) with a read of base+0, so no two card writes come back to back.");
    Pbool = secprop->Add_bool("sb opl status from card", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("sb, AdLib on the card (ports with 388-38b:8220): send every 388h status read to the card.\n"
                    "Off: the first read and reads while the game runs an OPL timer (AdLib detection) go to the card;\n"
                    "otherwise the bridge answers the card's timers-off status learned from that first read. Doom reads the status ~24 times per register write.");
    Pbool = secprop->Add_bool("sb self ack", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("sb ring: the bridge acknowledges the card's block IRQ (2xEh) as soon as it sees it, and\n"
                    "answers the game's own 2xEh reads during a transfer itself. For a card that waits for\n"
                    "the acknowledgement before its next block. Off by default (not yet tried on hardware).");
    Pbool = secprop->Add_bool("sim ack wait", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("backend=sim: the simulated card holds its next auto-init block until its IRQ is\n"
                    "acknowledged (2xEh read). A model to test, not a measured behaviour.");
    Pbool = secprop->Add_bool("sim sb16", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("backend=sim: the simulated card is a Sound Blaster 16 (DSP 4.11, 8-bit transfers only)\n"
                    "instead of a DSP 2.1. Games then ask mixer 82h whether an IRQ is the card's.");
    Pint = secprop->Add_int("sim opl status", Property::Changeable::OnlyAtStart, 6);
    Pint->Set_help("backend=sim: the OPL status the simulated card answers with no timer running: 6 (06h, the\n"
                   "OPL2 build, default) or 0 (00h, what the owner's picogus-sb-dbopl3 card answers: OPL3).");
    Pint = secprop->Add_int("sim stall ms", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("backend=sim: every 'sim stall every ms' of real time the emulator stops this long\n"
                   "while the simulated card plays on (Windows descheduling DOSBox-X). 0 = off.");
    Pint = secprop->Add_int("sim stall every ms", Property::Changeable::OnlyAtStart, 2000);
    Pint->Set_help("backend=sim: period of the injected emulator stalls.");
    Pint = secprop->Add_int("sim ppm", Property::Changeable::OnlyAtStart, -932);
    Pint->Set_help("backend=sim: the simulated card's clock against the host (the real card measured -932).");
    Pstring = secprop->Add_string("sim wav", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("backend=sim: write <this>-played.wav (what the card played) and <this>-ideal.wav (what a\n"
                      "real SB + 8237 would have played from guest memory at the same moments). Empty = none.");
    Pbool = secprop->Add_bool("sb irq from card", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb ring: time the game's IRQs by the card's own block-end IRQ (mixer 82h bit 0, read\n"
                    "only near each expected block end; the game's mixer index is put back). Off: from the\n"
                    "host clock alone (the card runs about 0.1% slow).");
    Pbool = secprop->Add_bool("sb mixer restore", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb ring (default on since 2026-12-14; proven on the card: Duke3D, ROTT, tool stage): after each game access to the mixer data\n"
                    "port while the card is in a transfer, write the card's mixer index back to 82h (then the\n"
                    "usual read of base+0), so the block-end IRQs keep coming from the card. A bridge card\n"
                    "write during a transfer. Off: polls stop until the card is idle; IRQs from the clock.");

    Pbool = secprop->Add_bool("sb clock steer", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb ring (2026-12-14, NOT YET RUN ON THE CARD): the bridge's position clock runs at the PicoGUS\n"
                    "firmware's rate for the time constant (its 44.1 kHz resampler, x2 per frame in SB Pro stereo),\n"
                    "steered from fresh card IRQs (at most +-0.5 %), and a block end counts as merged only when\n"
                    "the clock is more than a block plus 5 ms past it. Off: the nominal 1e6/(256-tc) (A/B).");

    Pbool = secprop->Add_bool("sb mixer 0e restore", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("sb ring (2026-12-14, NOT YET RUN ON THE CARD): at exit, after the finish with the card idle, put\n"
                    "mixer 0Eh back to mono when the game set SB Pro stereo (a DSP reset does not clear it; a later\n"
                    "mono program would play on a card left in stereo). Each write followed by a read.");

    Pint = secprop->Add_int("gus dma poll ms", Property::Changeable::OnlyAtStart, 1);
    Pint->Set_help("GUS upload: after the expected transfer time, read reg 41h for TC every this many ms.");

    Pbool = secprop->Add_bool("gus upload background", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("GUS DDMA upload: let the game run on while the card takes the data (about 4 ms for 512 bytes).\n"
                    "The game's card writes in that time are held and sent in order at the end; a card read waits for\n"
                    "the end. false = all of DOSBox-X waits for each upload. The first 32 uploads always do.");

    Pint = secprop->Add_int("gus min dma gap ms", Property::Changeable::OnlyAtStart, 2);
    Pint->Set_help("GUS upload: least real time between finishing one DDMA transfer and arming the next.");

    Pint = secprop->Add_int("gus dma max uploads", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("GUS: stop arming DDMA after this many uploads (0 = no limit). Later kicks get a fake TC\n"
                   "and no data, so a test can be bounded.");

    {
        const char *uploads[] = { "pio", "ddma", 0 };
        Pstring = secprop->Add_string("gus upload", Property::Changeable::OnlyAtStart, "ddma");
        Pstring->Set_values(uploads);
        Pstring->Set_help("How a GUS DMA upload reaches the card's DRAM:\n"
                          "  ddma  real IT8888 DDMA (default; proven 2026-12-12). Needs an it8888vdma that reports\n"
                          "        DDMA config settle; otherwise, and after any failed upload, the bridge uses pio.\n"
                          "  pio   the CPU writes it byte by byte, never arms DMA");
    }

    {
        const char *batch[] = { "auto", "off", 0 };
        Pstring = secprop->Add_string("gus batch", Property::Changeable::OnlyAtStart, "auto");
        Pstring->Set_values(batch);
        Pstring->Set_help("GUS PIO uploads as batches of port writes, one driver call per batch:\n"
                          "  auto  when the installed it8888vdma has PORT_BATCH (else one call per write)\n"
                          "  off   always one driver call per port write");
    }

    Pbool = secprop->Add_bool("gus pio word", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("GUS PIO: set the DRAM address with one 16-bit write instead of two byte writes\n"
                    "(2 instead of 3 driver calls per changed byte). Relies on the IT8888 splitting a\n"
                    "16-bit I/O write for the 8-bit card. Default on: proven on 2026-12-11\n"
                    "(Doom at 96% speed, 6.7 ms per 512-byte upload, clean sound).");

    Pbool = secprop->Add_bool("gus pio dword", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("GUS PIO: write each changed byte with ONE 32-bit write to base+104h (address\n"
                    "low, address high, a filler byte to 106h, the data byte to 107h) instead of a\n"
                    "16-bit address write plus a data write: one bus round trip per byte instead of two.\n"
                    "Relies on the IT8888 splitting a 32-bit I/O write low byte first. Default on:\n"
                    "io-timing on 2026-12-11 read the byte back correctly, 9.5 instead of 15 us per byte.\n"
                    "Off: the gus pio word path.");

    Pint = secprop->Add_int("gus reg write gap us", Property::Changeable::OnlyAtStart, 50);
    Pint->SetMinMax(0, 2000);
    Pint->Set_help("GUS: minimum real time in microseconds after the game writes a voice register\n"
                   "(00h-0Dh) before its next GF1 register write. The PicoGUS misses voice stops\n"
                   "written in a burst (droning notes). 0 = off.");

    Pbool = secprop->Add_bool("gus pio skip", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("GUS PIO: skip bytes the card already holds (the bridge keeps a copy of what it wrote).");

    Pbool = secprop->Add_bool("gus pio verify", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("GUS PIO: read 3 bytes of every upload of 512 bytes or less back from the card and\n"
                    "warn if they differ.");

    Pbool = secprop->Add_bool("gus irq trace", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("Write every GUS IRQ raise/lower (with the status port value), every read of\n"
                    "GF1 reg 8Fh and every timer control write to the trace file.");

    Pbool = secprop->Add_bool("gus pass latches", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("GUS: send the game's IRQ/DMA latch writes (base+0Bh) to the card. Off (default): the\n"
                    "card keeps its own IRQ/DMA setup, as in the proven it8888ctl tests.");

    Pbool = secprop->Add_bool("gus read after write", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("GUS: after a card write, read base+6 (IRQ status, no side effect) before the next DDMA arm, and\n"
                    "once more after the GF1 reset at exit, so the driver's rule 6 check sees a read. No wait after\n"
                    "the read. Off (default): as in the clean 2026-12-13 23:42 run (one rule 6 'no read' per upload).");
    Pbool = secprop->Add_bool("gus raw kick", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("GUS: send the game's DMA start value unchanged. Off (default): the DMA rate bits and\n"
                    "DMA IRQ enable are cleared on the card (fastest rate, like the proven 01h kick).");
    Pbool = secprop->Add_bool("trace io", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("With a trace file: write every guest port access, every guest IRQ raise/lower, and\n"
                    "every 100 ms the guest's CS:IP and BIOS tick count to it (not committed per line).");

    Pstring = secprop->Add_string("trace file", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("Write every bridge message and each DMA step to this file, flushed to disk\n"
                      "line by line, so it survives a hard freeze. Empty = off.");

    Pint = secprop->Add_int("gus voice watch ms", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("GUS: every this many ms (real time), read the card position of each voice left running\n"
                   "with rollover and no loop, and log any that ran over 1 KB past its end. 0 (default) = off.");

    Pint = secprop->Add_int("gus irq poll us", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("GUS: also read the card's IRQ status every this many us of emulated time (min 50),\n"
                   "so a voice IRQ reaches the game sooner. 0 (default) = only the 'status poll ms' poll.");

    Pint = secprop->Add_int("midi irq", Property::Changeable::OnlyAtStart, 9);
    Pint->Set_help("The IRQ a game gets from a MIDI port at 330-331 (in 'ports') in its intelligent mode, as old\n"
                   "Roland games want it. 9 (default) is the IRQ 2 of the real one. -1 = none. UART mode has none.");

    Pint = secprop->Add_int("status poll ms", Property::Changeable::OnlyAtStart, 2);
    Pint->Set_help("GUS: read the card's IRQ status port every this many ms of emulated time.\n"
                   "Each read is a round trip through the driver; 1 can starve the emulator.");
    Pbool = secprop->Add_bool("hardware irq", Property::Changeable::OnlyAtStart, false);
    Pbool->Set_help("card=gus (also with net and floppy), ne2k or generic: the card's real interrupt becomes 'irq'\n"
                    "in the guest, and the card's status is not polled. Needs the interrupt board on the ISA8888\n"
                    "and 'irq_try.ps1 -On' once. Without them card=gus and ne2k are polled as before.");
    Pint = secprop->Add_int("ne2k irq poll us", Property::Changeable::OnlyAtStart, 0);
    Pint->Set_help("card=ne2k: also read the 8390 ISR every this many us of emulated time, between\n"
                   "the 1 ms status polls, so a received frame reaches the packet driver sooner (0 = off).");

    const char *buses[] = { "auto", "8", "16", 0 };
    Pstring = secprop->Add_string("ne2k bus", Property::Changeable::OnlyAtStart, "auto");
    Pstring->Set_values(buses);
    Pstring->Set_help("card=ne2k: the slot the network card is in. 8 = an 8-bit slot (or a backplane fed by the\n"
                      "8-bit half of the connector): the card runs in byte mode with 8 KB of buffer, and DOS\n"
                      "still sees a 16-bit NE2000. auto = a Realtek RTL8019 is asked, other chips are taken for 16.");

    ISA8888_FDC_AddConfig(secprop);
    ISA8888_SCSI_AddConfig(secprop);
}

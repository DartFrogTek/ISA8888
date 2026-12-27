/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * DOSBox-X glue for a real floppy drive behind the ISA8888 bridge
 * ([isa8888] card = fdc): the drive on the card's FDC (87F0h) becomes A:
 * (or B:) in DOSBox-X, read only.  Every sector DOS or the BIOS asks for is
 * read from the real disk at that moment, through the MIT floppy core
 * (isa8888core/cards/isa8888_floppy.c), one track at a time with a
 * one-track cache.
 *
 * floppy = true with another card: the same, from a second ISA8888 (fdc slot),
 * while that card's bridge runs in isa8888.cpp.  With card = gus, fdc slot can
 * be the card's own ISA8888 (both on a backplane): then isa8888.cpp opens the
 * driver and hands this file its side of it (isa8888_share).
 *
 * The first read takes about 3-4 s (FDC reset, motor spin-up, two
 * recalibrates), then each new track roughly 0.3 s.  A thread of its own does
 * the reads (2026-12-23).  The program that asked waits in its DOS or BIOS
 * call, as on a real PC, and the machine around it goes on: timer, sound and
 * keyboard interrupts run (fdc_wait).  Where that is not safe, and with
 * `fdc background = false`, all of DOSBox-X waits, as before.
 *
 * Z:\SYSTEM\ISAFLOP.COM mounts, re-mounts (after a disk swap), unmounts and
 * shows the read counters.  backend = sim reads an image file through a
 * simulated FDC instead (`fdc image`), for testing with no card.
 *
 * Files: isa8888_fdc.cpp (this), isa8888core/cards/isa8888_floppy.[ch],
 *        isa8888core/fdc/fdc.c, isa8888core/include/isa8888/fdc.h,
 *        isa8888core/backends/sim/isa8888_fdc_sim.[ch], and the win32
 *        backend the other cards use (isa8888_backend_win32.c).
 */
#include <stdio.h>
#include <stdlib.h> /* atexit */
#include <string.h>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dosbox.h"
#include "logging.h"
#include "setup.h"
#include "control.h"
#include "pic.h"
#include "timer.h"
#include "mem.h"
#include "regs.h"
#include "cpu.h"
#include "callback.h"
#include "programs.h"
#include "bios_disk.h"
#include "dos_system.h"
#include "dos_inc.h"
#include "../dos/drives.h"

#include "isa8888_backend_win32.h"
#include "isa8888core/cards/isa8888_floppy.h"
#include "isa8888core/backends/sim/isa8888_fdc_sim.h"
#include "isa8888core/include/isa8888/it8888_cfg.h" /* window words: core hw/it8888_cfg.c */

/* dos_programs.cpp */
bool AttachToBiosByLetter(imageDisk *image, const char drive);
void DOS_EnableDriveMenu(char drv);
void MenuUnmountDrive(char drive);

static struct {
    isa8888_backend be;
    bool open = false;
    bool sim = false;
    bool shared = false;         /* be is a side of the other card's driver handle: never closed here */
    isa8888_floppy *f = NULL;
    bool tick = false;
    unsigned ticks = 0;
    char letter = 'A';
    bool automount = true;
    imageDisk *img = NULL;       /* the mounted disk (fatDrive holds the reference) */
    bool stop_reported = false;
    uint32_t bad_logged = 0;
    std::string start_err;       /* why there is no reader (ISAFLOP shows it) */
} fdc;

/* ---- the reader thread ----
   One read at a time.  While `job` is set, the thread alone uses fdc.f and
   fdc.be; otherwise only the emulator's thread does. */

struct fdc_job {
    uint32_t lba = 0;
    int rc = ISA8888_FLOPPY_FAILED;
    bool done = false;
    uint8_t data[512];
};

struct fdc_worker {
    std::mutex m;
    std::condition_variable cv;     /* any change of job, done or quit */
    std::shared_ptr<fdc_job> job;   /* shared: DOSBox-X can throw past the one who waits */
    bool quit = false;
    std::vector<std::string> log;   /* DOSBox-X's log is for the emulator's thread only */
    std::thread t;
};

/* On the heap: a thread that still runs at exit() must not lose its mutex. */
static fdc_worker *worker = NULL;

static struct {
    bool on = true;              /* fdc background */
    uint32_t background = 0;     /* reads the guest went on during */
    uint32_t blocking = 0;       /* reads all of DOSBox-X waited for */
    unsigned cb = 0;             /* the guest code that waits */
} bg;

static void fdc_log(void *, const char *msg) {
    if (worker && std::this_thread::get_id() == worker->t.get_id()) {
        std::lock_guard<std::mutex> l(worker->m);
        worker->log.push_back(msg);
    } else {
        LOG_MSG("ISA8888 FDC: %s", msg);
    }
}

static void fdc_log_flush(void) {
    std::vector<std::string> lines;
    if (worker == NULL) return;
    {
        std::lock_guard<std::mutex> l(worker->m);
        lines.swap(worker->log);
    }
    for (const std::string &s : lines) LOG_MSG("ISA8888 FDC: %s", s.c_str());
}

static void fdc_worker_main(fdc_worker *w) {
    if (!fdc.sim) isa8888_win32_thread_high();
    std::unique_lock<std::mutex> l(w->m);
    for (;;) {
        w->cv.wait(l, [w] { return w->job || w->quit; });
        if (!w->job) return;
        std::shared_ptr<fdc_job> j = w->job;
        l.unlock();
        const int rc = isa8888_floppy_read(fdc.f, j->lba, j->data);
        l.lock();
        j->rc = rc;
        j->done = true;
        w->job.reset();
        w->cv.notify_all();
    }
}

static bool fdc_busy(void) {
    if (worker == NULL) return false;
    std::lock_guard<std::mutex> l(worker->m);
    return (bool)worker->job;
}

/* Ends the thread, after the read it is doing. */
static void fdc_worker_stop(void) {
    if (worker == NULL) return;
    {
        std::lock_guard<std::mutex> l(worker->m);
        worker->quit = true;
    }
    worker->cv.notify_all();
    worker->t.join();
    fdc_log_flush();
    delete worker;
    worker = NULL;
}

/* May the guest run while this read waits?  Only when a DOS or BIOS call of a
   real mode program is what waits: CS:IP is right behind the callback opcode
   (FE 38 nn nn) that DOSBox-X is handling now.  Not from a timer event, the
   menu or an I/O port handler, where the CPU can be anywhere.  Not in V86 mode
   either: a multitasker there (Windows) could switch to another program in the
   middle of the call. */
static bool fdc_guest_can_run(void) {
    extern unsigned int last_callback; /* callback.cpp: 0 = none is being handled */
    if (!bg.on || last_callback == 0 || cpu.pmode || reg_eip < 4u || reg_eip > 0xFFFFu) return false;
    const PhysPt p = SegPhys(cs) + reg_eip - 4u;
    return mem_readb(p) == 0xFE && mem_readb(p + 1u) == 0x38 && mem_readw(p + 2u) == (uint16_t)last_callback;
}

/* The guest's wait: like HLT, gives up the time to the next event (a timer
   tick, a sound IRQ), so the wait keeps real time and costs the host little.
   CALLBACK_Idle does not: since 2024 it runs one cycle at a time. */
static Bitu fdc_wait_cb(void) {
    if (CPU_Cycles > 0) {
        CPU_IODelayRemoved += CPU_Cycles;
        CPU_Cycles = 0;
    }
    return CBRET_STOP;
}

/* Runs the guest's interrupts until its next event, then comes back here. */
static void fdc_guest_step(void) {
    if (bg.cb == 0) {
        bg.cb = (unsigned)CALLBACK_Allocate();
        CallBack_Handlers[bg.cb] = fdc_wait_cb;
        CALLBACK_SetDescription(bg.cb, "ISA8888 floppy wait");
    }
    const PhysPt p = CALLBACK_PhysPointer((Bitu)bg.cb);
    phys_writeb(p + 0, 0x90);
    phys_writeb(p + 1, 0x90);
    phys_writeb(p + 2, 0xFE);
    phys_writeb(p + 3, 0x38);
    phys_writew(p + 4, (uint16_t)bg.cb);
    const RealPt at = CALLBACK_RealPointer((Bitu)bg.cb);
    const Bitu old_if = GETFLAG(IF);
    const uint16_t old_cs = SegValue(cs);
    const uint32_t old_ip = reg_eip;
    SETFLAGBIT(IF, true); /* as the BIOS does while it waits for the drive */
    SegSet16(cs, RealSeg(at));
    reg_eip = RealOff(at);
    DOSBOX_RunMachine();
    reg_eip = old_ip;
    SegSet16(cs, old_cs);
    SETFLAGBIT(IF, old_if);
}

/* DOS is busy: a resident program that looks at the InDOS flag stays out. */
struct fdc_in_dos {
    const PhysPt flag;
    fdc_in_dos() : flag(PhysMake(DOS_SDA_SEG, DOS_SDA_OFS + 1)) { mem_writeb(flag, (uint8_t)(mem_readb(flag) + 1u)); }
    ~fdc_in_dos() { mem_writeb(flag, (uint8_t)(mem_readb(flag) - 1u)); }
};

/* For isa8888_cd.cpp, which reads in the emulator's thread: after a piece of a read the
   guest's interrupts (sound, timer) run until DOSBox-X's clock is at `until` (PIC_FullIndex). */
bool ISA8888_GuestCanRun(void) { return fdc_guest_can_run(); }
void ISA8888_GuestCatchUp(double until) {
    fdc_in_dos in_dos;
    while ((double)PIC_FullIndex() < until) fdc_guest_step();
}

/* One sector, for the emulator's thread. */
static int fdc_read(uint32_t lba, uint8_t *out) {
    if (worker == NULL) return isa8888_floppy_read(fdc.f, lba, out);
    /* from the track in memory: no wait */
    if (!fdc_busy() && isa8888_floppy_cached(fdc.f, lba)) return isa8888_floppy_read(fdc.f, lba, out);
    const bool guest = fdc_guest_can_run();
    std::shared_ptr<fdc_job> j = std::make_shared<fdc_job>();
    fdc_worker *const w = worker;
    j->lba = lba;
    {
        /* an interrupt routine that reads the disk during another read: that one ends first */
        std::unique_lock<std::mutex> l(w->m);
        w->cv.wait(l, [w] { return !w->job; });
        w->job = j;
    }
    w->cv.notify_all();
    if (guest) {
        ++bg.background;
        fdc_in_dos in_dos;
        for (;;) {
            {
                std::lock_guard<std::mutex> l(w->m);
                if (j->done) break;
            }
            fdc_guest_step(); /* can throw (DOSBox-X closes, the guest restarts): j stays valid */
        }
    } else {
        ++bg.blocking;
        std::unique_lock<std::mutex> l(w->m);
        w->cv.wait(l, [&j] { return j->done; });
    }
    fdc_log_flush();
    memcpy(out, j->data, 512);
    return j->rc;
}

/* ---- the disk DOSBox-X reads ---- */

class ISA8888FloppyDisk : public imageDisk {
public:
    explicit ISA8888FloppyDisk(const isa8888_fdc_geometry *g)
        : imageDisk((FILE *)NULL, NULL, (uint64_t)isa8888_fdc_total_sectors(g) * 512u, false) {
        diskimg = NULL;
        diskname = "ISA8888 real floppy";
        sector_size = 512;
        heads = g->heads;
        cylinders = g->cylinders;
        sectors = g->sectors_per_track;
        total = isa8888_fdc_total_sectors(g);
        image_length = (uint64_t)total * 512u;
        diskSizeK = image_length / 1024u;
        hardDrive = false;
        active = true;
        UpdateFloppyType();
    }
    /* Read_Sector turns C/H/S into an LBA with our geometry and calls this. */
    Int13Status Read_AbsoluteSector(uint32_t sectnum, void *data) override {
        uint8_t *out = (uint8_t *)data;
        if (sectnum >= total)
            return Int13Status::SectorNotFound;
        if (fdc.f == NULL) {
            memset(out, 0xF6, 512);
            return Int13Status::DriveNotReady;
        }
        const int rc = fdc_read(sectnum, out);
        switch (rc) {
        case ISA8888_FLOPPY_OK:
            return Int13Status::NoError;
        case ISA8888_FLOPPY_BAD_DATA:
            /* the bytes as the drive read them: DOS's FAT code takes them anyway */
            if (fdc.bad_logged++ < 50u)
                LOG_MSG("ISA8888 FDC: sector %u has a CRC error on every try: DOS gets the bytes as read",
                        (unsigned)sectnum);
            return Int13Status::DataError;
        case ISA8888_FLOPPY_NOT_FOUND:
            memset(out, 0xF6, 512);
            return Int13Status::SectorNotFound;
        case ISA8888_FLOPPY_STOPPED:
            memset(out, 0xF6, 512);
            if (!fdc.stop_reported) {
                fdc.stop_reported = true;
                LOG_MSG("ISA8888 FDC: card access stopped (a slow or refused access). Close DOSBox-X and restart "
                        "Windows from the Start menu before using the card again.");
            }
            return Int13Status::DriveNotReady;
        default:
            memset(out, 0xF6, 512);
            return Int13Status::ControllerFailure;
        }
    }
    Int13Status Write_AbsoluteSector(uint32_t, const void *) override {
        return Int13Status::WriteProtected; /* read only */
    }
    uint32_t total;
};

/* ---- mount / unmount ---- */

static bool fdc_is_ours(int d) {
    if (Drives[d] == NULL || fdc.img == NULL) return false;
    const fatDrive *fd = dynamic_cast<fatDrive *>(Drives[d]);
    return fd != NULL && fd->loadedDisk == fdc.img;
}

static void fdc_unmount(void) {
    const int d = fdc.letter - 'A';
    if (fdc_is_ours(d))
        MenuUnmountDrive(fdc.letter);
    fdc.img = NULL;
}

/* Reads the boot sector (the first read brings the drive up), takes the
   layout its BPB names, and mounts a FAT drive on it.  msg says why not. */
static bool fdc_mount(std::string &msg) {
    const int d = fdc.letter - 'A';
    char m[200];
    if (fdc.f == NULL) {
        msg = "no floppy reader: set [isa8888] enabled=true and card=fdc or floppy=true (see the DOSBox-X log)";
        return false;
    }
    if (isa8888_floppy_stopped(fdc.f)) {
        msg = "card access stopped this session: close DOSBox-X and restart Windows from the Start menu";
        return false;
    }
    if (Drives[d] != NULL) {
        sprintf(m, "%c: is already in use (mount -u %c first)", fdc.letter, fdc.letter);
        msg = m;
        return false;
    }
    uint8_t boot[512];
    isa8888_floppy_flush(fdc.f); /* a swapped disk: nothing from the last one's cache */
    const int rc = fdc_read(0, boot);
    if (rc != ISA8888_FLOPPY_OK) {
        msg = rc == ISA8888_FLOPPY_NOT_FOUND ? "no readable disk in the drive (no sector headers at 300 or 500 kbps)"
            : rc == ISA8888_FLOPPY_BAD_DATA  ? "the boot sector has a CRC error on every try"
            : rc == ISA8888_FLOPPY_STOPPED   ? "card access stopped (a slow or refused access): close DOSBox-X and restart Windows from the Start menu"
            : "the FDC did not answer (run dev_fdc_readid.ps1 once this boot; see the DOSBox-X log)";
        return false;
    }
    isa8888_floppy_adopt_bpb(fdc.f, boot);
    const isa8888_fdc_geometry *g = isa8888_floppy_geometry(fdc.f);

    imageDisk *img = new ISA8888FloppyDisk(g);
    img->Addref();
    std::vector<std::string> opts;
    opts.push_back("readonly");
    fatDrive *drv = new fatDrive(img, opts);
    if (!drv->created_successfully) {
        delete drv;
        img->Release();
        msg = "the disk has no DOS file system DOSBox-X can read (not a DOS disk?)";
        return false;
    }
    img->Release(); /* fatDrive holds its own reference */

    DriveManager::AppendDisk(d, drv);
    DriveManager::InitializeDrive(d);
    const uint8_t media = boot[21] >= 0xF0 ? boot[21] : (g->sectors_per_track == 15 ? 0xF9 : g->sectors_per_track == 8 ? 0xFF : 0xFD);
    mem_writeb(Real2Phys(dos.tables.mediaid) + (unsigned)d * dos.tables.dpb_size, media);
    {
        /* the volume label, as IMGMOUNT does */
        RealPt save_dta = dos.dta();
        dos.dta(dos.tables.tempdta);
        DriveManager::CycleDisks(d, true);
        char root[7] = { fdc.letter, ':', '\\', '*', '.', '*', 0 };
        DOS_FindFirst(root, DOS_ATTR_VOLUME);
        dos.dta(save_dta);
    }
    AttachToBiosByLetter(img, fdc.letter);
    DOS_EnableDriveMenu(fdc.letter);
    fdc.img = img;
    sprintf(m, "%c: is the real floppy (%s, read only)", fdc.letter, g->short_name);
    msg = m;
    LOG_MSG("ISA8888 FDC: %s", m);
    return true;
}

/* ---- ISAFLOP.COM ---- */

class ISAFLOP : public Program {
public:
    void Run(void) override {
        if (cmd->FindExist("/?", false) || cmd->FindExist("-?", false)) {
            WriteOut("Mounts the real floppy drive on the ISA8888 card's FDC (read only).\n\n"
                     "ISAFLOP       mount it (again: after a disk swap)\n"
                     "ISAFLOP /U    unmount it\n"
                     "ISAFLOP /S    read counters\n");
            return;
        }
        if (fdc.f == NULL) {
            if (fdc.start_err.empty())
                WriteOut("ISAFLOP: no floppy reader. Set [isa8888] enabled=true and card=fdc or floppy=true.\n");
            else
                WriteOut("ISAFLOP: no floppy reader: %s\n", fdc.start_err.c_str());
            return;
        }
        const int d = fdc.letter - 'A';
        if (cmd->FindExist("/s", true) || cmd->FindExist("-s", true)) {
            isa8888_floppy_stats st;
            isa8888_floppy_get_stats(fdc.f, &st);
            WriteOut("%s: %s\n", fdc.sim ? "simulated FDC" : "real FDC", isa8888_floppy_geometry(fdc.f)->short_name);
            WriteOut("sector reads %u (cache hits %u), track reads %u (clean %u, partial %u, failed %u)\n",
                     (unsigned)st.sector_reads, (unsigned)st.cache_hits, (unsigned)st.track_reads,
                     (unsigned)st.track_ok, (unsigned)st.track_partial, (unsigned)st.track_failed);
            WriteOut("single-sector tries %u, CRC errors kept %u, not found %u\n", (unsigned)st.sector_tries,
                     (unsigned)st.sector_bad, (unsigned)st.sector_not_found);
            WriteOut("bring-ups %u, recalibrates %u, seeks %u, motor offs %u, slowest port access %u us%s\n",
                     (unsigned)st.bringups, (unsigned)st.recalibrates, (unsigned)st.seeks, (unsigned)st.motor_offs,
                     (unsigned)st.slowest_us, isa8888_floppy_stopped(fdc.f) ? ", CARD ACCESS STOPPED" : "");
            WriteOut("waits with sound and interrupts going on %u, with all of DOSBox-X waiting %u\n",
                     (unsigned)bg.background, (unsigned)bg.blocking);
            return;
        }
        const bool unmount = cmd->FindExist("/u", true) || cmd->FindExist("-u", true);
        if (Drives[d] != NULL) {
            if (!fdc_is_ours(d)) {
                WriteOut("ISAFLOP: %c: is mounted to something else. Unmount it first (mount -u %c).\n", fdc.letter,
                         fdc.letter);
                return;
            }
            fdc_unmount();
            if (DOS_GetDefaultDrive() == d) DOS_SetDrive(ZDRIVE_NUM);
        }
        if (unmount) {
            WriteOut("%c: unmounted.\n", fdc.letter);
            return;
        }
        WriteOut("Reading the floppy (the first read spins the drive up, about 4 s)...\n");
        std::string msg;
        const bool ok = fdc_mount(msg);
        WriteOut("%s%s.\n", ok ? "" : "ISAFLOP: ", msg.c_str());
    }
};

static void ISAFLOP_ProgramStart(Program **make) { *make = new ISAFLOP; }

/* ---- lifetime ---- */

static void fdc_tick(void) {
    /* every 100 ms: motor off and cache drop after the idle time */
    if (fdc.f && ++fdc.ticks % 100u == 0u && !fdc_busy())
        isa8888_floppy_poll(fdc.f);
}

void ISA8888_FDC_Stop(void) {
    if (fdc.tick) {
        TIMER_DelTickHandler(fdc_tick);
        fdc.tick = false;
    }
    fdc_worker_stop();
    if (fdc.f) {
        isa8888_floppy_stats st;
        isa8888_floppy_get_stats(fdc.f, &st);
        LOG_MSG("ISA8888 FDC: %u sector reads, %u track reads (%u partial, %u failed), %u CRC errors kept, %u not found, slowest port access %u us",
                (unsigned)st.sector_reads, (unsigned)st.track_reads, (unsigned)st.track_partial,
                (unsigned)st.track_failed, (unsigned)st.sector_bad, (unsigned)st.sector_not_found,
                (unsigned)st.slowest_us);
        LOG_MSG("ISA8888 FDC: waits: %u with the guest's interrupts going on, %u with all of DOSBox-X waiting",
                (unsigned)bg.background, (unsigned)bg.blocking);
        isa8888_floppy_destroy(fdc.f); /* motor off, if card access is still allowed */
        fdc.f = NULL;
    }
    if (fdc.open) {
        if (fdc.sim) isa8888_fdc_sim_close(&fdc.be); else if (!fdc.shared) isa8888_win32_close(&fdc.be);
        memset(&fdc.be, 0, sizeof(fdc.be));
        fdc.open = false;
    }
    /* a mounted A: stays until DOS drops it; its reads now answer "not ready" */
}

/* DOSBox-X can leave through exit() (E_Exit) in the middle of a read: let it
   end, so that no DMA channel stays armed, then motor off and close. */
static void fdc_atexit(void) {
    if (fdc.f) ISA8888_FDC_Stop();
}

/* No floppy this session, and ISAFLOP says why. */
void ISA8888_FDC_Refuse(const char *why) {
    LOG_MSG("ISA8888 FDC: %s. No floppy.", why);
    fdc.start_err = why;
}

/* Does one of the IT8888's six I/O windows (cfg58-6C) cover these ports?
   values gets what they hold.  Config reads only: be is the driver itself, and
   no DMA channel may be armed. */
bool ISA8888_WindowOpen(const isa8888_backend *be, unsigned port, unsigned len, std::string *values) {
    char m[32];
    values->clear();
    for (uint8_t reg = 0x58; reg <= 0x6C; reg += 4) {
        uint32_t c = 0;
        if (isa8888_win32_cfg_read(be, reg, &c) != 0) c = 0;
        else if (isa8888_cfg_pos_covers(c, (uint16_t)port, len)) return true;
        sprintf(m, "%scfg%02X=%08X", reg == 0x58 ? "" : " ", reg, (unsigned)c);
        *values += m;
    }
    return false;
}

/* The FDC's real base port, if a window of the IT8888 opens it; 0 and the
   reason in why if not.  The setup scripts set the windows once per boot. */
unsigned ISA8888_FDC_Window(Section_prop *section, const isa8888_backend *be, std::string &why) {
    unsigned base = (unsigned)section->Get_hex("fdc base");
    if (base == 0) {
        /* 3F0h in this card's own port block (8000h, or 9000h for a second card) */
        uint16_t alias = 0;
        if (isa8888_win32_alias(be, &alias) != 0) {
            why = "could not ask the driver for the card's port block";
            return 0;
        }
        base = alias + 0x7F0u;
    }
    std::string values;
    if (ISA8888_WindowOpen(be, base, 8, &values)) return base;
    char m[80];
    sprintf(m, "the FDC window %04X-%04X is not open (", base, base + 7u);
    why = m + values + "): set the card up once this boot";
    return 0;
}

/* slot: which ISA8888 (empty: IT8888_CARD, or the only one).  With side, the
   floppy controller is on the other card's ISA8888: side is its half of that
   driver handle and side_base the FDC's port from ISA8888_FDC_Window. */
void ISA8888_FDC_Start(Section_prop *section, const char *slot, const isa8888_backend *side, unsigned side_base) {
    char err[400];
    ISA8888_FDC_Stop();
    fdc.stop_reported = false;
    fdc.bad_logged = 0;
    fdc.img = NULL;
    fdc.start_err.clear();
    const std::string drive = section->Get_string("fdc drive");
    fdc.letter = (drive == "b" || drive == "B") ? 'B' : 'A';
    fdc.automount = section->Get_bool("fdc automount");
    bg.on = section->Get_bool("fdc background");
    bg.background = bg.blocking = 0;
    unsigned base = side_base;
    fdc.sim = side == NULL && std::string(section->Get_string("backend")) == "sim";
    fdc.shared = side != NULL;
    memset(&fdc.be, 0, sizeof(fdc.be));
    if (side != NULL) {
        fdc.be = *side;
    } else if (fdc.sim) {
        base = (unsigned)section->Get_hex("fdc base");
        if (base == 0) base = 0x87F0u;
        isa8888_fdc_sim_opts so;
        memset(&so, 0, sizeof(so));
        std::string image = section->Get_string("fdc image");
        so.base = (uint16_t)base;
        so.image = image.c_str();
        so.real_time = 1; /* the emulator waits as it would for the card */
        if (isa8888_fdc_sim_open(&fdc.be, &so, err, sizeof(err)) != 0) {
            LOG_MSG("ISA8888 FDC: %s. No floppy.", err);
            fdc.start_err = err;
            return;
        }
        LOG_MSG("ISA8888 FDC: SIMULATED FDC (backend=sim) with '%s': no driver, no hardware", image.c_str());
    } else {
#ifdef ISA8888_NO_DRIVER
        LOG_MSG("ISA8888 FDC: this is the simulator-only build: only backend=sim works. No floppy.");
        fdc.start_err = "this is the simulator-only build: only backend=sim works";
        return;
#else
        if (isa8888_win32_open_named(&fdc.be, slot, 0, err, sizeof(err)) != 0) {
            LOG_MSG("ISA8888 FDC: %s. No floppy.", err);
            fdc.start_err = err;
            return;
        }
        fdc.open = true;
        {
            char ver[160];
            if (isa8888_win32_driver_version(&fdc.be, ver, sizeof(ver)) == 0)
                LOG_MSG("ISA8888 FDC: %s", ver);
        }
        std::string why;
        base = ISA8888_FDC_Window(section, &fdc.be, why);
        if (base == 0) {
            why += " (dev_fdc_readid.ps1)";
            ISA8888_FDC_Refuse(why.c_str());
            isa8888_win32_close(&fdc.be);
            fdc.open = false;
            return;
        }
#endif
    }
    fdc.open = true;
    isa8888_floppy_opts fo;
    memset(&fo, 0, sizeof(fo));
    std::string geom = section->Get_string("fdc geometry");
    fo.base = (uint16_t)base;
    fo.geometry = geom.c_str();
    fo.retries = (unsigned)section->Get_int("fdc retries");
    fo.motor_off_ms = (unsigned)section->Get_int("fdc motor off ms");
    fo.log = fdc_log;
    fdc.f = isa8888_floppy_create(&fdc.be, &fo, err, sizeof(err));
    if (fdc.f == NULL) {
        LOG_MSG("ISA8888 FDC: %s. No floppy.", err);
        ISA8888_FDC_Stop();
        fdc.start_err = err;
        return;
    }
    if (bg.on) {
        worker = new fdc_worker;
        try {
            std::lock_guard<std::mutex> l(worker->m); /* worker->t is set before the thread looks at it */
            worker->t = std::thread(fdc_worker_main, worker);
        } catch (const std::exception &) {
            LOG_MSG("ISA8888 FDC: no thread for the floppy: DOSBox-X waits while it reads");
            delete worker;
            worker = NULL;
        }
    }
    static bool atexit_added = false;
    if (!atexit_added) {
        atexit(fdc_atexit);
        atexit_added = true;
    }
    TIMER_AddTickHandler(fdc_tick);
    fdc.tick = true;
    LOG_MSG("ISA8888 FDC: floppy reader ready (%s FDC at %04Xh%s, geometry %s): %c: %s", fdc.sim ? "simulated" : "real",
            base, fdc.shared ? " on the card's own ISA8888" : "", geom.c_str(), fdc.letter, fdc.automount ? "mounts when DOS starts" : "mount it with ISAFLOP");
}

/* ISAFLOP.COM on Z:\SYSTEM.  Called from Add_VFiles (dosbox-x-fdc.patch), so
   it comes back each time DOSBox-X rebuilds Z: (DOS start, MOUNT, RESCAN):
   a file registered once from here was gone after the next rebuild. */
void ISA8888_SCSI_AddVFiles(void); /* isa8888_scsi.cpp: ISASCSI.COM */
void ISA8888_FDC_AddVFiles(void) {
    PROGRAMS_MakeFile("ISAFLOP.COM", ISAFLOP_ProgramStart, "/SYSTEM/");
    ISA8888_SCSI_AddVFiles();
}

/* Before AUTOEXEC.BAT: the drive, if fdc automount. */
void ISA8888_FDC_ShellReady(Section *) {
    fdc.img = NULL; /* a new DOS kernel: no drive of ours is mounted */
    if (fdc.f == NULL || !fdc.automount) return;
    std::string msg;
    if (!fdc_mount(msg))
        LOG_MSG("ISA8888 FDC: %c: not mounted: %s. Type ISAFLOP to try again.", fdc.letter, msg.c_str());
}

void ISA8888_FDC_AddConfig(Section_prop *secprop) {
    Prop_bool *Pbool;
    Prop_string *Pstring;
    Prop_hex *Phex;
    Prop_int *Pint;

    Pstring = secprop->Add_string("fdc slot", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("card=fdc or floppy=true: which ISA8888 has the floppy controller (as for slot).\n"
                      "Needed with floppy=true; with card=fdc, empty = slot. With card=gus it can be the same\n"
                      "ISA8888 as slot, when both cards sit on one backplane.");

    Phex = secprop->Add_hex("fdc base", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("card=fdc: the real FDC's base port (0 = 7F0 in the card's port block: 87F0, opened by cfg60 or cfg64 = E30087F0;\n"
                   "the setup scripts set it once per boot).");

    const char *geoms[] = { "auto", "360k", "360k-250", "320k", "320k-250", "1200k", 0 };
    Pstring = secprop->Add_string("fdc geometry", Property::Changeable::OnlyAtStart, "auto");
    Pstring->Set_values(geoms);
    Pstring->Set_help("card=fdc: how to read the disk. auto = 360K at 300 kbps (a 360K disk in the 1.2 MB drive),\n"
                      "then 1.2 MB at 500 kbps if no sector headers answer; a 320K disk is taken from its boot sector.\n"
                      "360k-250 and 320k-250: a 360 KB drive (250 kbps).");

    Pint = secprop->Add_int("fdc retries", Property::Changeable::OnlyAtStart, 5);
    Pint->Set_help("card=fdc: tries per sector after a track read stopped at it (CRC error or not found).");

    Pint = secprop->Add_int("fdc motor off ms", Property::Changeable::OnlyAtStart, 3000);
    Pint->Set_help("card=fdc: idle time before the motor goes off and the track cache is dropped.");

    const char *drives[] = { "a", "b", 0 };
    Pstring = secprop->Add_string("fdc drive", Property::Changeable::OnlyAtStart, "a");
    Pstring->Set_values(drives);
    Pstring->Set_help("card=fdc: the DOS drive letter for the real floppy.");

    Pbool = secprop->Add_bool("fdc automount", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("card=fdc: mount the floppy when DOS starts (before AUTOEXEC.BAT). false = type ISAFLOP.");

    Pbool = secprop->Add_bool("fdc background", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("Sound, timer and keyboard interrupts go on while a program waits for the floppy, as on a\n"
                    "real PC. false = all of DOSBox-X waits.");

    Pstring = secprop->Add_string("fdc image", Property::Changeable::OnlyAtStart, "");
    Pstring->Set_help("card=fdc with backend=sim: the raw disk image the simulated drive holds (360K, 320K or 1.2 MB).");
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * DOSBox-X glue for a hard disk on a SCSI card behind the ISA8888 bridge: the
 * card is a UMAX UDS-IS11 (or another with a 53C400A), the disk whatever is on
 * its cable, such as a BlueSCSI with an image on its SD card.  Since 2026-12-29 also
 * for a hard disk or a CompactFlash card on an IDE port, such as a Sound Blaster's:
 *
 *     ISAIDE C         makes it C: (see ISAIDE /?)
 *
 * One of the two at a time.  `ide port` and `ide control` name its ports; the port has to
 * be switched on already (`it8888ctl ide-test`, once per boot; dev_ide.ps1 does it).
 *
 *     ISASCSI C        makes it C: (see ISASCSI /?)
 *
 * The program is on Z:\SYSTEM.  DOSBox-X's own FAT code does the files; it asks
 * this file for sectors.  What DOS writes is on the disk within half a second:
 * a copy changes the file table for every 2 KB, and this way it goes out once for
 * many of them.  The disk is also the BIOS's, so a DOS that is on it can be started (BOOT C:).
 *
 * [isa8888] `scsi port` names the card's 16 ports as `ports` has them.  A
 * program needs none of them, so they can sit where nobody looks:
 *
 *     ports=1340-134f:8340,1379:8379,1779:8779
 *     scsi port=1340
 *     scsi wake=1779
 *
 * The UDS-IS11 sleeps after power-on; `it8888ctl scsi-test` wakes it, once per
 * boot (dev_scsi.ps1 does all of this).  A fault in the chip's buffer can take it
 * off the bus again: `scsi wake` is ISA port 779h as `ports` has it (379h must be
 * 400h below it), and then this file wakes the card itself.
 *
 * Speed: two bytes take one port access through the chip's 128-byte buffer, about
 * ten by hand.  The buffer is 16 bits wide, so the card has to be in a 16-bit slot
 * for it.  Whether it works is tried at each mount (the first 32 KB both ways).  Linux knows of DTC436 chips that corrupt writes through it now and
 * then, so every sector written is read back and compared; at the first wrong one
 * writing goes on by hand.  DOSBox-X waits for the card, and a DOS program's
 * interrupts get their time after every 4 KB, as with the CD-ROM drive.
 *
 * Files: isa8888_scsi.cpp (this), isa8888core/cards/isa8888_scsi.[ch] (the card);
 *        patches/dosbox-x-scsi.patch builds them.
 */
#include <stdio.h>
#include <string.h>
#include <string>
#include <time.h>
#include <vector>

#include "dosbox.h"
#include "logging.h"
#include "setup.h"
#include "control.h"
#include "mem.h"
#include "pic.h"
#include "timer.h"
#include "programs.h"
#include "bios_disk.h"
#include "dos_system.h"
#include "dos_inc.h"
#include "../dos/drives.h"

#include "isa8888core/cards/isa8888_scsi.h"
#include "isa8888core/cards/isa8888_fat16.h"
/* here and not in the project files, so that a tree that was patched before needs no new patch */
#include "isa8888core/cards/isa8888_ide.c"
#include "isa8888core/cards/isa8888_ide_disk.c"

#define SD_LINE 8u            /* sectors read in one go */
#define SD_LINES 64u          /* 256 KB remembered */
#define SD_TRY 64u            /* sectors for the first try, both ways */
#define SD_WAIT_MS 300u       /* a changed sector waits this long for more */
#define SD_WAITING 16u        /* and at most this many lines of them wait */
#define SD_TICK 4u            /* sectors written in one go from the timer: about as long as SD_LINE read */

/* isa8888.cpp: the running bridge as a set of port calls */
bool ISA8888_PortCalls(isa8888_backend *be, unsigned first, unsigned last);
/* isa8888_fdc.cpp: the wait of a DOS program for a real disk */
bool ISA8888_GuestCanRun(void);
void ISA8888_GuestCatchUp(double until);
/* dos_programs.cpp */
bool AttachToBiosByLetter(imageDisk *image, const char drive);
void DetachFromBios(imageDisk *image);
void DOS_EnableDriveMenu(char drv);
void MenuUnmountDrive(char drive);

static struct {
    isa8888_backend be;
    isa8888_scsi s;
    bool ide = false;         /* the disk is on the IDE port, `d`; else on the SCSI card, `s` */
    isa8888_ide_disk d;
    const char *kind = "SCSI";
    bool ready = false;       /* a disk was found and answers */
    int id = 0;
    char name[32] = "";
    uint32_t total = 0;       /* its sectors */
    uint16_t port = 0, wake = 0, isa = 0;   /* the card's first port and 779h as the guest has them, and the first port on the ISA bus */
    int fast = 0;             /* ISA8888_SCSI_FAST_*: what goes through the chip's buffer */
    bool trying = false;      /* which way works is still to be found */
    bool readonly = false;
    imageDisk *img = NULL;    /* the mounted disk (fatDrive holds the reference) */
    char letter = 'C';
    struct { uint32_t first; uint8_t have, changed; uint32_t since; uint64_t used; uint8_t data[SD_LINE * 512u]; } line[SD_LINES];
    uint64_t clock = 0;
    bool lost = false;        /* something that waited could not be written: no more writing */
    bool tick = false;
    unsigned n_bus = 0, n_refused = 0;
    uint64_t n_read = 0, n_cached = 0, us_read = 0, n_written = 0, us_written = 0, n_retry = 0, n_again = 0, n_fail = 0;
} sd;

static void sd_sleep(void *, uint32_t ms) { SDL_Delay(ms); }

/* After a fault in the fast mode: the chip as it was, awake.  false = it is gone */
static bool sd_again(void) {
    const isa8888_scsi old = sd.s;
    int rc = isa8888_scsi_open(&sd.s, &sd.be, sd.port);
    if (rc == 1 && sd.wake) {
        LOG_MSG("ISA8888: %s: the chip is off the bus: waking it again", sd.kind);
        if (isa8888_scsi_wake(&sd.be, sd.wake, (uint16_t)(sd.wake - 0x400u), sd.isa, sd.port) < 0) return false;
        rc = isa8888_scsi_open(&sd.s, &sd.be, sd.port);
    }
    if (rc) return false;
    sd.s.how = old.how;
    sd.s.no_end = old.no_end;
    sd.s.unsure = old.unsure;
    return isa8888_scsi_reset(&sd.s) == 0;
}
static void sd_forget(void) {
    for (unsigned i = 0; i < SD_LINES; ++i) sd.line[i].have = sd.line[i].changed = 0;
}
static void sd_gone(void) {
    if (sd.ready) LOG_MSG("ISA8888: %s: a card access failed, the disk is not used any more", sd.kind);
    sd.ready = false;
}

/* one command, again after "I was reset" and after a bus reset: 0 = done, 1 = not, -1 = the card is gone */
static int sd_cmd(int id, const uint8_t *cdb, int n, uint8_t *in, const uint8_t *out, uint32_t len, int fast) {
    static const uint8_t ask[6] = {3, 0, 0, 0, 18, 0};
    uint8_t st, sense[18];
    uint32_t got;
    for (int turn = 0; turn < 6; ++turn) {
        st = 0xFF;
        sd.s.fast = fast & sd.fast;
        int rc = out ? isa8888_scsi_write(&sd.s, id, cdb, n, out, len, &got, &st) : isa8888_scsi_cmd(&sd.s, id, cdb, n, in, len, &got, &st);
        const bool was_fast = (sd.s.fast & (out ? ISA8888_SCSI_FAST_WRITE : ISA8888_SCSI_FAST_READ)) != 0;
        sd.s.fast = 0;
        if (rc < 0) { sd_gone(); return -1; }
        if (rc == 0 && st == 0) return got == len || cdb[0] < 0x20 ? 0 : 1;
        ++sd.n_retry;
        if (rc == 2) {
            LOG_MSG("ISA8888: %s: command %02X: %s, after %lu of %lu bytes (bus %02X/%d)", sd.kind, cdb[0], sd.s.why ? sd.s.why : "it went wrong", (unsigned long)got, (unsigned long)len,
                    sd.s.at_fault[0], sd.s.at_fault[1]);
            /* a fault on the bus is no reason to go slow, unless they come again and again */
            if (was_fast && (sd.s.buffer_fault || ++sd.n_bus > 8)) {
                sd.fast &= ~(out ? ISA8888_SCSI_FAST_WRITE : ISA8888_SCSI_FAST_READ);
                if (!sd.trying) LOG_MSG("ISA8888: %s: %s goes on by hand", sd.kind, out ? "writing" : "reading");
                if (!sd_again()) { sd_gone(); return -1; }
            }
        } else if (rc == 0 && st == 2) {
            memset(sense, 0, sizeof(sense));
            rc = isa8888_scsi_cmd(&sd.s, id, ask, 6, sense, 18, &got, &st);
            if (rc < 0) { sd_gone(); return -1; }
            const unsigned key = sense[2] & 15u;
            if (rc == 0 && key != 6 && !(key == 2 && sense[12] == 4)) {   /* neither "reset" nor "getting ready" */
                LOG_MSG("ISA8888: %s: command %02X: the disk says %X/%02X/%02X%s", sd.kind, cdb[0], key, sense[12], sense[13], key == 7 ? " (write-protected)" : "");
                /* medium, hardware, aborted: a BlueSCSI answers 3/0C/02 when one transfer to its SD card had a
                   bad CRC (seen 2026-12-27), and takes the same sectors a moment later */
                if ((key != 3 && key != 4 && key != 0x0B) || turn > 3) return 1;
                ++sd.n_refused;
                SDL_Delay(50u << turn);
            }
            if (key == 2) SDL_Delay(300);
        } else if (rc == 1) {
            if (turn) return 1;
        } else SDL_Delay(20);     /* busy */
    }
    return 1;
}
static int sd_blocks(uint32_t lba, unsigned n, uint8_t *in, const uint8_t *out, int fast) {
    if (sd.ide) {
        const uint32_t again = sd.d.n_again;
        const int rc = out ? isa8888_ide_disk_write(&sd.d, lba, n, out) : isa8888_ide_disk_read(&sd.d, lba, n, in);
        sd.n_retry += sd.d.n_again - again;
        if (rc || sd.d.n_again != again) LOG_MSG("ISA8888: IDE: sector %lu: %s (status %02X, error %02X)%s", (unsigned long)lba, sd.d.why ? sd.d.why : "no answer", sd.d.status, sd.d.error, rc ? "" : ": it worked again");
        if (rc < 0) sd_gone();
        return rc;
    }
    const uint8_t c[10] = {(uint8_t)(out ? 0x2A : 0x28), 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba, 0,
                           (uint8_t)(n >> 8), (uint8_t)n, 0};
    return sd_cmd(sd.id, c, 10, in, out, n * 512u, fast);
}

/* writes, reads back and compares; n <= SD_TRY */
static bool sd_write(uint32_t lba, unsigned n, const uint8_t *data) {
    static uint8_t back[SD_TRY * 512u];
    const uint64_t t0 = sd.be.now_us(sd.be.ctx);
    bool good = false;
    if (sd.ide) {                         /* it compares by itself */
        const uint32_t again = sd.d.n_rewritten;
        good = sd_blocks(lba, n, NULL, data, 0) == 0;
        sd.n_again += sd.d.n_rewritten - again;
        if (good && sd.d.n_rewritten != again) LOG_MSG("ISA8888: IDE: sector %lu came back different after writing: written again", (unsigned long)lba);
    } else for (int turn = 0; turn < 3 && !good; ++turn) {
        const int fast = turn ? 0 : ISA8888_SCSI_FAST_READ | ISA8888_SCSI_FAST_WRITE;
        const bool was = (sd.fast & ISA8888_SCSI_FAST_WRITE) && !turn;
        if (sd_blocks(lba, n, NULL, data, fast) != 0 || sd_blocks(lba, n, back, NULL, fast) != 0) break;
        good = !memcmp(back, data, n * 512u);
        if (good) break;
        ++sd.n_again;
        LOG_MSG("ISA8888: %s: sector %lu came back different after writing%s", sd.kind, (unsigned long)lba, was ? ": writing goes on by hand" : "");
        /* was it the way back? */
        if (sd_blocks(lba, n, back, NULL, 0) != 0) break;
        good = !memcmp(back, data, n * 512u);
        if (good && (sd.fast & ISA8888_SCSI_FAST_READ)) LOG_MSG("ISA8888: %s: it was the reading that was wrong: that goes on by hand too", sd.kind);
        sd.fast &= good ? 0 : ~ISA8888_SCSI_FAST_WRITE;
    }
    if (sd.ready) sd.us_written += sd.be.now_us(sd.be.ctx) - t0;
    if (good) sd.n_written += n;
    else { ++sd.n_fail; LOG_MSG("ISA8888: %s: sector %lu was not written", sd.kind, (unsigned long)lba); }
    return good;
}

/* up to `most` of the changed sectors of a line; false = they are lost */
static bool sd_flush(unsigned i, unsigned most) {
    auto &l = sd.line[i];
    unsigned a = 0, n = 0;
    if (!l.changed) return true;
    while (!(l.changed >> a & 1)) ++a;
    while (n < most && a + n < SD_LINE && (l.changed >> (a + n) & 1)) ++n;
    if (!sd.ready || !sd_write(l.first + a, n, l.data + a * 512u)) {
        if (!sd.lost) LOG_MSG("ISA8888: %s: what DOS wrote before could not be written to the disk: no more is taken", sd.kind);
        sd.lost = true;
        l.have = l.changed = 0;
        return false;
    }
    l.changed &= (uint8_t)~(((1u << n) - 1u) << a);
    return true;
}
/* the line that waits longest; SD_LINES = none.  *n = how many wait */
static unsigned sd_oldest(unsigned *n) {
    unsigned k = SD_LINES;
    const uint32_t now = (uint32_t)GetTicks();
    *n = 0;
    for (unsigned i = 0; i < SD_LINES; ++i)
        if (sd.line[i].changed) {
            ++*n;
            if (k == SD_LINES || now - sd.line[i].since > now - sd.line[k].since) k = i;
        }
    return k;
}
static void sd_flush_all(void) {
    unsigned n;
    for (unsigned k; (k = sd_oldest(&n)) != SD_LINES;) (void)sd_flush(k, SD_LINE);
}
/* every ms of DOSBox-X's time, never in the middle of a command: everything here runs in one thread */
static void sd_tick(void) {
    static unsigned div;
    unsigned n;
    if (++div & 15u) return;
    const unsigned k = sd_oldest(&n);
    if (k != SD_LINES && (uint32_t)GetTicks() - sd.line[k].since >= SD_WAIT_MS) (void)sd_flush(k, SD_TICK);
}

class ISA8888ScsiDisk : public imageDisk {
public:
    ISA8888ScsiDisk() : imageDisk((FILE *)NULL, NULL, (uint64_t)sd.total * 512u, false) {
        diskimg = NULL;
        diskname = std::string("ISA8888 ") + sd.kind + " disk " + sd.name;
        hardDrive = true;
        image_length = (uint64_t)sd.total * 512u;
        LBA = sd.total;
        diskSizeK = image_length / 1024u;
        Set_Geometry(16, sd.total / (16u * 63u), 63, 512);
        Set_GeometryForHardDisk();       /* as the first partition has it */
        active = true;
    }
    Int13Status Read_AbsoluteSector(uint32_t lba, void *data) override {
        if (lba >= sd.total) return Int13Status::SectorNotFound;
        const uint32_t first = lba - lba % SD_LINE;
        const unsigned at = lba % SD_LINE;
        unsigned i, k = 0;
        for (i = 0; i < SD_LINES && !(sd.line[i].have && sd.line[i].first == first); ++i)
            if (sd.line[i].used < sd.line[k].used) k = i;
        if (i < SD_LINES) k = i;
        auto &l = sd.line[k];
        const bool there = i < SD_LINES && (l.have >> at & 1);
        const double emu = (double)PIC_FullIndex();
        const uint64_t t0 = there || !sd.ready ? 0 : sd.be.now_us(sd.be.ctx);
        if (!there) {
            if (!sd.ready) return Int13Status::DriveNotReady;
            /* by hand one is slow enough */
            unsigned a = at, n = 1;
            if (sd.fast & ISA8888_SCSI_FAST_READ) { a = 0; n = sd.total - first < SD_LINE ? sd.total - first : SD_LINE; }
            if (i == SD_LINES) {
                while (l.changed) (void)sd_flush(k, SD_LINE);
                l.have = 0;
                l.first = first;
            }
            if (l.changed) { a = at; n = 1; }        /* not over what waits */
            if (sd_blocks(first + a, n, l.data + a * 512u, NULL, ISA8888_SCSI_FAST_READ) != 0) {
                if (i == SD_LINES) l.have = 0;
                ++sd.n_fail;
                LOG_MSG("ISA8888: %s: sector %lu cannot be read", sd.kind, (unsigned long)lba);
                return sd.ready ? Int13Status::DataError : Int13Status::DriveNotReady;
            }
            l.have |= (uint8_t)(((1u << n) - 1u) << a);
            sd.n_read += n;
            sd.us_read += sd.be.now_us(sd.be.ctx) - t0;
        } else ++sd.n_cached;
        l.used = ++sd.clock;
        memcpy(data, l.data + at * 512u, 512);
        /* no command is under way and nothing here is needed any more: an interrupt may read this disk too */
        if (!there && ISA8888_GuestCanRun()) ISA8888_GuestCatchUp(emu + (double)(sd.be.now_us(sd.be.ctx) - t0) / 1000.0);
        return Int13Status::NoError;
    }
    Int13Status Write_AbsoluteSector(uint32_t lba, const void *data) override {
        if (sd.readonly) return Int13Status::WriteProtected;
        if (lba >= sd.total) return Int13Status::SectorNotFound;
        if (!sd.ready) return Int13Status::DriveNotReady;
        if (sd.lost) return Int13Status::ControllerFailure;
        const double emu = (double)PIC_FullIndex();
        const uint64_t t0 = sd.be.now_us(sd.be.ctx);
        const uint32_t first = lba - lba % SD_LINE;
        const uint8_t bit = (uint8_t)(1u << lba % SD_LINE);
        unsigned i, k = 0, n;
        for (i = 0; i < SD_LINES && !((sd.line[i].have) && sd.line[i].first == first); ++i)
            if (sd.line[i].used < sd.line[k].used) k = i;
        bool out = false;
        if (i == SD_LINES) {
            while (sd.line[k].changed) { out = true; (void)sd_flush(k, SD_LINE); }
            sd.line[k].have = 0;
            sd.line[k].first = first;
        } else k = i;
        auto &l = sd.line[k];
        l.used = ++sd.clock;
        if ((l.have & bit) && !memcmp(l.data + lba % SD_LINE * 512u, data, 512)) return Int13Status::NoError;   /* it is there already */
        if (!l.changed) l.since = (uint32_t)GetTicks();
        memcpy(l.data + lba % SD_LINE * 512u, data, 512);
        l.have |= bit;
        l.changed |= bit;
        k = sd_oldest(&n);
        if (n > SD_WAITING) { out = true; while (sd.line[k].changed) (void)sd_flush(k, SD_LINE); }
        if (sd.lost) return sd.ready ? Int13Status::ControllerFailure : Int13Status::DriveNotReady;
        if (out && ISA8888_GuestCanRun()) ISA8888_GuestCatchUp(emu + (double)(sd.be.now_us(sd.be.ctx) - t0) / 1000.0);
        return Int13Status::NoError;
    }
};

/* ---- the card and its disk ---- */

static void sd_text(char *to, const uint8_t *from, unsigned n) {
    while (n && (from[n - 1] == ' ' || !from[n - 1])) --n;
    for (unsigned i = 0; i < n; ++i) *to++ = from[i] >= 32 && from[i] < 127 ? (char)from[i] : '.';
    *to = 0;
}
/* finds the card and the disk (`want` = its SCSI ID, -1 = the first); msg says why not */
static bool sd_start(int want, std::string &msg) {
    static const uint8_t inq[6] = {0x12, 0, 0, 0, 36, 0}, tur[6] = {0}, cap[10] = {0x25};
    static uint8_t a[SD_TRY * 512u], b[SD_TRY * 512u];
    Section_prop *section = static_cast<Section_prop *>(control->GetSection("isa8888"));
    const unsigned port = section ? (unsigned)section->Get_hex("scsi port") : 0;
    char m[200];
    int id, rc;
    sd.ready = sd.lost = false;
    sd_forget();
    sd.n_bus = sd.n_refused = 0;
    sd.n_read = sd.n_cached = sd.us_read = sd.n_written = sd.us_written = sd.n_retry = sd.n_again = sd.n_fail = 0;
    if (sd.ide) {
        const unsigned cmd = section ? (unsigned)section->Get_hex("ide port") : 0, ctl = section ? (unsigned)section->Get_hex("ide control") : 0;
        if (!cmd || !ctl) { msg = "no IDE port: [isa8888] ide port and ide control are not set (dev_ide.ps1 sets them)"; return false; }
        if (!ISA8888_PortCalls(&sd.be, ctl, ctl) || !ISA8888_PortCalls(&sd.be, cmd, cmd + 7u)) { msg = "no bridge, or `ide port` or `ide control` is not in its `ports` (see the DOSBox-X log)"; return false; }
        sd.be.sleep_ms = sd_sleep;
        rc = isa8888_ide_disk_open(&sd.d, &sd.be, (uint16_t)cmd, (uint16_t)ctl, want);
        if (rc) { msg = sd.d.why ? sd.d.why : "no drive answers"; if (rc == 1) msg += ". The port is switched on by it8888ctl ide-test, once per boot"; return false; }
        sd.id = sd.d.id;
        strcpy(sd.name, sd.d.name);
        sd.total = sd.d.total;
        sd.fast = ISA8888_SCSI_FAST_READ;          /* a whole line in one go */
        sd.ready = true;
        sprintf(m, "%s, %s, %lu MB", sd.id ? "slave" : "master", sd.name, (unsigned long)(sd.total / 2048u));
        LOG_MSG("ISA8888: IDE: %s", m);
        msg = std::string("IDE: ") + m;
        return true;
    }
    if (!port) { msg = "no card: [isa8888] scsi port is not set (dev_scsi.ps1 sets it)"; return false; }
    sd.port = (uint16_t)port;
    sd.wake = (uint16_t)section->Get_hex("scsi wake");
    sd.isa = (uint16_t)(port & 0x3FFu);
    if (sd.wake && !(ISA8888_PortCalls(&sd.be, sd.wake, sd.wake) && ISA8888_PortCalls(&sd.be, sd.wake - 0x400u, sd.wake - 0x400u))) {
        LOG_MSG("ISA8888: %s: `scsi wake` is not in `ports`: a card that goes to sleep stays asleep", sd.kind);
        sd.wake = 0;
    }
    if (!ISA8888_PortCalls(&sd.be, port, port + 15u)) { msg = "no bridge, or `scsi port` is not in its `ports` (see the DOSBox-X log)"; return false; }
    sd.be.sleep_ms = sd_sleep;
    rc = isa8888_scsi_open(&sd.s, &sd.be, (uint16_t)port);
    if (rc < 0) { msg = "a card access failed (see the DOSBox-X log)"; return false; }
    if (rc) { msg = "no SCSI chip answers. A UDS-IS11 sleeps until it8888ctl scsi-test has woken it, once per boot"; return false; }
    if (isa8888_scsi_reset(&sd.s) != 0) { msg = "a card access failed (see the DOSBox-X log)"; return false; }
    sd.fast = 0;
    for (id = want < 0 ? 0 : want; id < 7; ++id) {
        rc = sd_cmd(id, inq, 6, a, NULL, 36, 0);
        if (rc < 0) { msg = "a card access failed (see the DOSBox-X log)"; return false; }
        if (!rc && a[0] == 0) break;       /* a disk, and it is there */
        if (want >= 0) { id = 7; break; }
    }
    if (id == 7) { msg = want < 0 ? "no disk answers at any SCSI ID" : "no disk answers at that SCSI ID"; return false; }
    sd.id = id;
    sd_text(sd.name, a + 8, 24);
    if (sd_cmd(id, tur, 6, a, NULL, 0, 0) != 0 || sd_cmd(id, cap, 10, a, NULL, 8, 0) != 0) { msg = "the disk is not ready (see the DOSBox-X log)"; return false; }
    sd.total = ((uint32_t)a[0] << 24 | (uint32_t)a[1] << 16 | (uint32_t)a[2] << 8 | a[3]) + 1u;
    if (a[4] || a[5] || a[6] != 2 || a[7]) { msg = "the disk does not have 512-byte blocks"; return false; }
    if (sd.total < 2048u) { msg = "the disk is too small, or too big"; return false; }
    sd.ready = true;
    if (sd_blocks(0, SD_TRY, a, NULL, 0) != 0) { sd.ready = false; msg = "its first sectors cannot be read (see the DOSBox-X log)"; return false; }
    if (section->Get_bool("scsi fast")) {
        /* as it8888ctl scsi-test: 16 bits at a time, the same from the buffer's reset, then bytes */
        static const int way[4] = {0, ISA8888_SCSI_RESET_FIRST, ISA8888_SCSI_BYTES, ISA8888_SCSI_BYTES | ISA8888_SCSI_RESET_FIRST};
        for (int w = sd.be.port_read16 ? 0 : 2; w < 4; ++w) {
            sd.fast = ISA8888_SCSI_FAST_READ | ISA8888_SCSI_FAST_WRITE;
            sd.s.how = way[w];
            memset(b, 0xA5, sizeof(b));
            sd.trying = true;
            rc = sd_blocks(0, SD_TRY, b, NULL, ISA8888_SCSI_FAST_READ);
            sd.trying = false;
            if (rc < 0) { msg = "a card access failed (see the DOSBox-X log)"; return false; }
            if (!rc && !memcmp(a, b, sizeof(a)) && (sd.fast & ISA8888_SCSI_FAST_READ)) break;
            sd.fast = 0;
        }
    }
    sprintf(m, "SCSI: ID %d, %s, %lu MB, %s", id, sd.name, (unsigned long)(sd.total / 2048u), !sd.fast ? "by hand" : sd.s.how & ISA8888_SCSI_BYTES ? "through the chip's buffer, a byte at a time" : "through the chip's buffer, 16 bits at a time");
    LOG_MSG("ISA8888: %s", m);
    msg = m;
    return true;
}

/* nothing in the first 64 KB, or FFh as new flash memory has: 1 = blank, 0 = not, -1 = cannot be read */
static int sd_blank(void) {
    static uint8_t a[SD_TRY * 512u];
    uint8_t all = 0;
    for (uint32_t lba = 0; lba < 128u; lba += SD_TRY) {
        if (sd_blocks(lba, SD_TRY, a, NULL, ISA8888_SCSI_FAST_READ) != 0) return -1;
        for (unsigned i = 0; i < sizeof(a); ++i)
            if (!lba && !i && (a[0] == 0 || a[0] == 0xFF)) all = a[0];
            else if (a[i] != all) return 0;
    }
    return 1;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFFu); put16(p + 2, v >> 16); }
static void put_chs(uint8_t *p, uint32_t lba, unsigned heads) {
    uint32_t c = lba / (heads * 63u), h = lba / 63u % heads, s = lba % 63u + 1u;
    if (c > 1023u) { c = 1023u; h = heads - 1u; s = 63u; }
    p[0] = (uint8_t)h;
    p[1] = (uint8_t)(s | (c >> 2 & 0xC0u));
    p[2] = (uint8_t)c;
}
/* One FAT16 partition over the disk (2 GB at most, so that a cluster is never over 32 KB, DOS's limit).  The partition table is written last. */
static bool sd_format(std::string &msg) {
    static uint8_t w[SD_TRY * 512u];
    const unsigned heads = sd.total <= 1024u * 16u * 63u ? 16u : 255u;
    const uint32_t start = 63u;
    uint32_t end = sd.total / (heads * 63u) * (heads * 63u), size, per = 4, fat = 1, clusters = 0;
    if (sd.total < 32768u) { msg = "the disk is too small for FAT16 (16 MB)"; return false; }
    if (end - start > 4191000u) end = 4191000u / (heads * 63u) * (heads * 63u);
    size = end - start;
    for (;; per *= 2) {
        for (fat = 1;; ++fat) {
            clusters = (size - 1u - 2u * fat - 32u) / per;
            if ((clusters + 2u) * 2u <= fat * 512u) break;
        }
        if (clusters <= 65500u) break;
    }
    memset(w, 0, sizeof(w));
    /* nothing from before that still looks like a partition table while this runs, or after it */
    if (!sd_write(0, start, w)) { msg = "writing failed (see the DOSBox-X log)"; return false; }
    const uint32_t system = 1u + 2u * fat + 32u;
    for (uint32_t k = 0; k < system; k += SD_TRY)
        if (!sd_write(start + k, system - k < SD_TRY ? system - k : SD_TRY, w)) { msg = "writing failed (see the DOSBox-X log)"; return false; }
    put32(w, 0xFFFFFFF8u);
    if (!sd_write(start + 1u, 1, w) || !sd_write(start + 1u + fat, 1, w)) { msg = "writing failed (see the DOSBox-X log)"; return false; }
    memset(w, 0, 512);
    memcpy(w, "\xEB\x3C\x90" "MSDOS5.0", 11);
    put16(w + 11, 512);
    w[13] = (uint8_t)per;
    put16(w + 14, 1);
    w[16] = 2;
    put16(w + 17, 512);
    put16(w + 19, size < 65536u ? size : 0);
    w[21] = 0xF8;
    put16(w + 22, fat);
    put16(w + 24, 63);
    put16(w + 26, heads);
    put32(w + 28, start);
    put32(w + 32, size < 65536u ? 0 : size);
    w[36] = 0x80;
    w[38] = 0x29;
    put32(w + 39, (uint32_t)time(NULL));
    memcpy(w + 43, "NO NAME    FAT16   ", 19);
    memcpy(w + 62, fat16_boot, sizeof(fat16_boot));
    w[510] = 0x55; w[511] = 0xAA;
    if (!sd_write(start, 1, w)) { msg = "writing failed (see the DOSBox-X log)"; return false; }
    memset(w, 0, 512);
    memcpy(w, fat16_mbr, sizeof(fat16_mbr));
    put32(w + 440, (uint32_t)time(NULL) ^ 0x49534138u);
    w[446] = 0x80;
    put_chs(w + 447, start, heads);
    w[450] = size < 65536u ? 4 : 6;
    put_chs(w + 451, end - 1u, heads);
    put32(w + 454, start);
    put32(w + 458, size);
    w[510] = 0x55; w[511] = 0xAA;
    if (!sd_write(0, 1, w)) { msg = "writing failed (see the DOSBox-X log)"; return false; }
    LOG_MSG("ISA8888: %s: formatted: FAT16, %lu MB, clusters of %u KB", sd.kind, (unsigned long)(size / 2048u), (unsigned)(per / 2u));
    return true;
}

/* ---- mount / unmount ---- */

static bool sd_is_ours(int d) {
    if (d < 0 || Drives[d] == NULL || sd.img == NULL) return false;
    const fatDrive *fd = dynamic_cast<fatDrive *>(Drives[d]);
    return fd != NULL && fd->loadedDisk == sd.img;
}
static bool sd_mount(std::string &msg) {
    const int d = sd.letter - 'A';
    char m[200];
    imageDisk *img = new ISA8888ScsiDisk;
    img->Addref();
    std::vector<std::string> opts;
    if (sd.readonly) opts.push_back("readonly");
    fatDrive *drv = new fatDrive(img, opts);
    if (!drv->created_successfully) {
        delete drv;
        img->Release();
        msg = "the disk has no DOS file system DOSBox-X can use (see the DOSBox-X log)";
        return false;
    }
    DriveManager::AppendDisk(d, drv);
    DriveManager::InitializeDrive(d);
    mem_writeb(Real2Phys(dos.tables.mediaid) + (unsigned)d * dos.tables.dpb_size, drv->GetMediaByte());
    {
        /* the volume label, as IMGMOUNT does */
        RealPt save_dta = dos.dta();
        dos.dta(dos.tables.tempdta);
        DriveManager::CycleDisks(d, true);
        char root[7] = {sd.letter, ':', '\\', '*', '.', '*', 0};
        DOS_FindFirst(root, DOS_ATTR_VOLUME);
        dos.dta(save_dta);
    }
    AttachToBiosByLetter(img, sd.letter);
    DOS_EnableDriveMenu(sd.letter);
    sd.img = img;
    if (!sd.tick) TIMER_AddTickHandler(sd_tick);
    sd.tick = true;
    img->Release();                      /* fatDrive and the BIOS hold their own */
    if (sd.ide) sprintf(m, "%c: is the IDE disk (%s, %s, %lu MB%s)", sd.letter, sd.id ? "slave" : "master", sd.name, (unsigned long)(sd.total / 2048u), sd.readonly ? ", read only" : "");
    else sprintf(m, "%c: is the SCSI disk (ID %d, %s, %lu MB%s)", sd.letter, sd.id, sd.name, (unsigned long)(sd.total / 2048u), sd.readonly ? ", read only" : "");
    msg = m;
    LOG_MSG("ISA8888: %s: %s", sd.kind, m);
    return true;
}

static unsigned long sd_rate(uint64_t sectors, uint64_t us) { return (unsigned long)(us ? sectors * 500000u / us : 0); }
static std::string sd_counts(void) {
    char m[400];
    sprintf(m, "%lu KB read at %lu KB/s, %lu KB written and compared at %lu KB/s; %lu commands sent again, %lu sectors written again, %u writes or reads refused by the disk, %lu looks into a change of the bus, %lu failed",
            (unsigned long)(sd.n_read / 2u), sd_rate(sd.n_read, sd.us_read), (unsigned long)(sd.n_written / 2u), sd_rate(sd.n_written, sd.us_written),
            (unsigned long)sd.n_retry, (unsigned long)sd.n_again, sd.n_refused, (unsigned long)(sd.ide ? 0 : sd.s.unsure), (unsigned long)sd.n_fail);
    return m;
}

class ISADISK : public Program {
public:
    explicit ISADISK(bool on_ide) : ide(on_ide) {}
    const bool ide;
    void Run(void) override {
        std::string msg, arg;
        int want = -1;
        if (cmd->FindExist("/?", false) || cmd->FindExist("-?", false)) {
            if (ide) WriteOut("Makes a hard disk or CompactFlash card on the ISA8888's IDE port a drive letter.\n\n"
                     "ISAIDE [C] [/SLAVE] [/R]   C: (or another letter) is the disk, /R read only\n"
                     "ISAIDE [C] /FORMAT         the same for a blank disk: makes a FAT16 partition first\n"
                     "ISAIDE [C] /FORMAT /ERASE  also if there is something on it: ALL OF IT IS LOST\n"
                     "ISAIDE /S                  what was read and written so far\n"
                     "ISAIDE /U                  the drive letter is free again\n\n"
                     "What DOS writes is on the disk within half a second. The partition is 2 GB at most.\n");
            else WriteOut("Makes the hard disk on the ISA8888's SCSI card a drive letter.\n\n"
                     "ISASCSI [C] [/ID:n] [/R]   C: (or another letter) is the disk, /R read only\n"
                     "ISASCSI [C] /FORMAT        the same for a blank disk: makes a FAT16 partition first\n"
                     "ISASCSI /S                 what was read and written so far\n"
                     "ISASCSI /U                 the drive letter is free again\n\n"
                     "Without /ID it takes the first disk on the cable. What DOS writes is on the disk\n"
                     "within half a second. /FORMAT refuses a disk with anything in its first 64 KB.\n");
            return;
        }
        const char *me = ide ? "ISAIDE" : "ISASCSI";
        if (sd.img && sd.ide != ide && sd_is_ours(sd.letter - 'A')) { WriteOut("%s: %s is in use: its /U first.\n", me, ide ? "ISASCSI" : "ISAIDE"); return; }
        if (sd.ide != ide) { sd.img = NULL; sd.ready = false; sd.ide = ide; sd.kind = ide ? "IDE" : "SCSI"; }
        const bool erase = ide && cmd->FindExist("/erase", true);
        if (ide && cmd->FindExist("/slave", true)) want = 1;
        const bool format = cmd->FindExist("/format", true), ro = cmd->FindExist("/r", true), un = cmd->FindExist("/u", true), st = cmd->FindExist("/s", true);
        for (unsigned i = 1; i <= cmd->GetCount(); ++i) {
            cmd->FindCommand(i, arg);
            if (!ide && arg.size() == 5 && !strncasecmp(arg.c_str(), "/id:", 4) && arg[4] >= '0' && arg[4] <= '6') want = arg[4] - '0';
            else if (!un && !st && (arg.size() == 1 || (arg.size() == 2 && arg[1] == ':')) && toupper(arg[0]) >= 'C' && toupper(arg[0]) <= 'Y') {
                if (!sd_is_ours(sd.letter - 'A')) sd.letter = (char)toupper(arg[0]);
                else if (sd.letter != toupper(arg[0])) { WriteOut("%s: the disk is %c: already (/U first).\n", me, sd.letter); return; }
            } else { WriteOut("%s: what is %s? %s /? has the list.\n", me, arg.c_str(), me); return; }
        }
        const int d = sd.letter - 'A';
        if (st) { WriteOut("%s\n", sd_counts().c_str()); return; }
        if (sd_is_ours(d)) {
            if (!un) { WriteOut("%s: the disk is %c: already.\n", me, sd.letter); return; }
            if (DOS_GetDefaultDrive() == d) DOS_SetDrive(ZDRIVE_NUM);
            sd_flush_all();
            LOG_MSG("ISA8888: %s: %s", sd.kind, sd_counts().c_str());
            imageDisk *img = sd.img;
            img->Addref();
            MenuUnmountDrive(sd.letter);
            DetachFromBios(img);
            img->Release();
            sd.img = NULL;
            sd.ready = false;
            WriteOut(sd.lost ? "%c: is free again. Some of what DOS wrote is NOT on the disk (see the DOSBox-X log).\n" : "%c: is free again.\n", sd.letter);
            return;
        }
        if (un) { WriteOut("%s: the disk has no drive letter.\n", me); return; }
        if (Drives[d] != NULL) { WriteOut("%s: %c: is in use. Another letter, or mount -u %c first.\n", me, sd.letter, sd.letter); return; }
        sd.readonly = ro;
        if (!sd_start(want, msg)) { LOG_MSG("ISA8888: %s: not mounted: %s", sd.kind, msg.c_str()); WriteOut("%s: %s.\n", me, msg.c_str()); return; }
        WriteOut("%s\n", msg.c_str());
        const int blank = sd_blank();
        if (blank < 0) msg = "its first sectors cannot be read (see the DOSBox-X log)";
        else if (format && !blank && !erase) msg = ide ? "this disk is not blank, so it is not formatted. Nothing was written. /ERASE with it formats all the same, and all on it is lost"
                                                       : "this disk is not blank, so it is not formatted. Nothing was written";
        else if (erase && !format) msg = "/ERASE goes with /FORMAT";
        else if (format && ro) msg = "/FORMAT and /R do not go together";
        else if (blank && !format) msg = std::string("this disk is blank. ") + me + " /FORMAT makes a DOS partition on it";
        else {
            if (format) WriteOut("Formatting...\n");
            if ((!format || sd_format(msg)) && sd_mount(msg)) { WriteOut("%s.\n", msg.c_str()); return; }
        }
        sd.ready = false;
        LOG_MSG("ISA8888: %s: not mounted: %s", sd.kind, msg.c_str());
        WriteOut("%s: %s.\n", me, msg.c_str());
    }
};
static void ISASCSI_ProgramStart(Program **make) { *make = new ISADISK(false); }
static void ISAIDE_ProgramStart(Program **make) { *make = new ISADISK(true); }

/* from isa8888_fdc.cpp, each time DOSBox-X rebuilds Z: */
void ISA8888_SCSI_AddVFiles(void) { 
    PROGRAMS_MakeFile("ISASCSI.COM", ISASCSI_ProgramStart, "/SYSTEM/");
    PROGRAMS_MakeFile("ISAIDE.COM", ISAIDE_ProgramStart, "/SYSTEM/");
}

/* from isa8888.cpp, before the bridge stops */
void ISA8888_SCSI_Stop(void) {
    if (sd.ready) sd_flush_all();
    if (sd.tick) TIMER_DelTickHandler(sd_tick);
    sd.tick = false;
    if (sd.ready && (sd.n_read || sd.n_written)) LOG_MSG("ISA8888: %s: %s", sd.kind, sd_counts().c_str());
    sd.ready = false;
}

void ISA8888_SCSI_AddConfig(Section_prop *secprop) {
    Prop_hex *Phex = secprop->Add_hex("scsi port", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("A SCSI card with a 53C400A (UMAX UDS-IS11): the first of its 16 ports, as `ports` has them. ISASCSI\n"
                   "then makes the hard disk on its cable a drive letter. 0 = no such card.");
    Phex = secprop->Add_hex("scsi wake", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("ISA port 779h as `ports` has it, with 379h 400h below it: a UDS-IS11 that stops answering is\n"
                   "woken through them. 0 = not.");
    Phex = secprop->Add_hex("ide port", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("An IDE port, such as a Sound Blaster's: the first of its 8 ports, as `ports` has them. ISAIDE then makes\n"
                   "the hard disk or CompactFlash card on it a drive letter. 0 = none.");
    Phex = secprop->Add_hex("ide control", Property::Changeable::OnlyAtStart, 0);
    Phex->Set_help("The control port that goes with `ide port` (ISA port 3EEh with 1E8h, 3F6h with 1F0h), as `ports` has it.");
    Prop_bool *Pbool = secprop->Add_bool("scsi fast", Property::Changeable::OnlyAtStart, true);
    Pbool->Set_help("Use the SCSI chip's 128-byte buffer if it works (it is tried first, and what is written is read back).\n"
                    "false = every byte by hand, about four times slower.");
}

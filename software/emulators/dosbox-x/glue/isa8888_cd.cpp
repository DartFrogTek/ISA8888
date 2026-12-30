/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * DOSBox-X glue for a Panasonic CD-ROM drive behind the ISA8888 bridge, such as
 * the one a PicoGUS shows in its USB and Sound Blaster modes (its disc is an
 * image on the USB stick in the card).
 *
 *     IMGMOUNT D ISA8888-CD -t iso
 *
 * makes it a drive letter.  DOSBox-X's own MSCDEX and ISO 9660 code do the rest:
 * they ask this file for sectors, tracks and CD music instead of an image file.
 * DOSBox-X's DOS loads no CD driver, so the drive's own CDMKE.SYS is not needed;
 * a DOS that is booted in DOSBox-X can load it, the ports are there for it.
 *
 * The drive's ports 250h-253h must be in `ports` of [isa8888].  They are used
 * through the bridge, like a program's own accesses, so its rules hold here too.
 * CD music comes out of the card's audio jack; DOSBox-X's mixer has no part in it.
 *
 * Reading is port I/O by hand, about 165 KB/s, and DOSBox-X waits meanwhile.  When a
 * DOS program is what waits, its interrupts get their time after every two sectors
 * (about 24 ms), so its sound goes on; otherwise it is CD_AHEAD sectors at a time.
 *
 * Next to a Sound Blaster (card = sb, a PicoGUS in that mode has both) the bridge
 * gives each access of the drive the same care as the game's own.
 *
 * Another image in the card: the next look at a file or directory notices and
 * reads the new disc's directory.  A read of a file that was open fails.
 *
 * Files: isa8888_cd.cpp (this), isa8888core/cards/isa8888_mke.[ch] (the drive);
 *        patches/dosbox-x-cdrom.patch asks ISA8888_NewCdrom for the drive.
 */
#include <stdio.h>
#include <string.h>
#include <string>

#include "dosbox.h"
#include "logging.h"
#include "mem.h"
#include "pic.h"
#include "timer.h"
#include "dos_system.h"
#include "dos_inc.h"
#include "../dos/cdrom.h"

#include "isa8888core/cards/isa8888_mke.h"

#define CD_PORT 0x250u
#define CD_AHEAD 4u           /* sectors read in one go when a program reads on */
#define CD_LOOK_MS 200u       /* the drive's status is this fresh for a program that asks often */
#define CD_WAIT_MS 8000u      /* a USB stick needs a few seconds after the card starts */

/* isa8888.cpp: the running bridge as a set of port calls; false = no bridge, or
   the drive's ports are not in `ports` */
bool ISA8888_PortCalls(isa8888_backend *be, unsigned first, unsigned last);

class CDROM_Interface_ISA8888 : public CDROM_Interface {
public:
    bool SetDevice(const char *path, int forceCD) override;
    bool GetUPC(unsigned char &attr, char *upc) override { attr = 0; upc[0] = 0; return true; }
    bool GetAudioTracks(int &stTrack, int &end, TMSF &leadOut) override;
    bool GetAudioTrackInfo(int track, TMSF &start, unsigned char &attr) override;
    bool GetAudioSub(unsigned char &attr, unsigned char &track, unsigned char &index, TMSF &relPos, TMSF &absPos) override;
    bool GetAudioStatus(bool &playing, bool &pause) override;
    bool GetMediaTrayStatus(bool &mediaPresent, bool &mediaChanged, bool &trayOpen) override;
    bool PlayAudioSector(unsigned long start, unsigned long len) override;
    bool PauseAudio(bool resume) override;
    bool StopAudio(void) override;
    void ChannelControl(TCtrl) override {}
    bool ReadSectors(PhysPt buffer, bool raw, unsigned long sector, unsigned long num) override;
    bool ReadSectorsHost(void *buffer, bool raw, unsigned long sector, unsigned long num) override;
    bool LoadUnloadMedia(bool) override { return true; }
    ~CDROM_Interface_ISA8888() override;
    bool audio_only(void) const { return tracks > 0 && !data_tracks; }
    bool other_disc(void);    /* true once after a change of discs: read the directory again */

private:
    bool toc(void);           /* what is on the disc */
    bool look(bool now);      /* the status; false = the drive is gone */
    bool ok(int rc);
    bool sector(uint32_t lba, const uint8_t *&p);

    isa8888_backend be = {};
    bool gone = true;         /* no access any more: the bridge stopped, or the drive does not answer */
    uint8_t st = 0;
    uint32_t look_t = 0;
    bool changed = false;     /* for GetMediaTrayStatus, once */
    bool stale = false;       /* another disc is in, and DOSBox-X still has the old one's directory */
    unsigned tracks = 0, data_tracks = 0;
    struct { uint32_t lba; bool data; } track[99] = {};
    uint32_t total = 0;
    uint32_t discs = 0;       /* counts changes of discs */
    uint8_t buf[CD_AHEAD * COOKED_SECTOR_SIZE] = {};
    uint32_t have = 0, have_n = 0;
    bool paused = false;
    uint64_t n_read = 0, n_fail = 0, n_us = 0;
};

/* isa8888_fdc.cpp: the wait of a DOS program for the real floppy, used here too */
bool ISA8888_GuestCanRun(void);
void ISA8888_GuestCatchUp(double until);

static uint32_t cd_ms(void) { return (uint32_t)GetTicks(); }

bool CDROM_Interface_ISA8888::ok(int rc) {
    if (rc < 0 && !gone) {
        gone = true;
        LOG_MSG("ISA8888: CD-ROM: a card access failed, the drive is not used any more");
    }
    return rc == 0;
}

bool CDROM_Interface_ISA8888::toc(void) {
    uint8_t first, last, data;
    unsigned i;
    tracks = data_tracks = 0;
    have_n = 0;
    paused = false;
    if (!ok(isa8888_mke_info(&be, CD_PORT, &first, &last, &total)) || first != 1 || !last || last > 99 || !total) return false;
    for (i = 0; i < last; ++i) {
        if (!ok(isa8888_mke_track(&be, CD_PORT, (uint8_t)(i + 1u), &track[i].lba, &data))) return false;
        track[i].data = data != 0;
        data_tracks += data;
    }
    tracks = last;
    return true;
}

bool CDROM_Interface_ISA8888::look(bool now) {
    uint8_t code;
    const bool had = (st & ISA8888_MKE_DISC) != 0;
    if (gone) return false;
    if (!now && cd_ms() - look_t < CD_LOOK_MS) return true;
    if (!ok(isa8888_mke_status(&be, CD_PORT, &st))) return false;
    look_t = cd_ms();
    code = 0;
    if ((st & ISA8888_MKE_ERROR) && !ok(isa8888_mke_errors(&be, CD_PORT, &code))) return false;
    if (code == ISA8888_MKE_CHANGED || had != ((st & ISA8888_MKE_DISC) != 0)) {
        changed = true;
        ++discs;
        tracks = 0;
        have_n = 0;
        if (st & ISA8888_MKE_DISC) {
            if (toc()) LOG_MSG("ISA8888: CD-ROM: another disc: %u tracks, %lu MB", tracks, (unsigned long)(total / 512u));
            else LOG_MSG("ISA8888: CD-ROM: another disc, but the drive does not say what is on it");
        } else LOG_MSG("ISA8888: CD-ROM: no disc any more");
        /* a DOS booted in DOSBox-X keeps its own directory; nobody would call other_disc for it */
        stale = !dos_kernel_disabled;
    }
    return true;
}

bool CDROM_Interface_ISA8888::other_disc(void) {
    (void)look(false);
    if (!stale) return false;
    stale = false;
    return true;
}

bool CDROM_Interface_ISA8888::SetDevice(const char *, int) {
    char ver[13];
    uint8_t code;
    const uint32_t t0 = cd_ms();
    if (!ISA8888_PortCalls(&be, CD_PORT, CD_PORT + 3u)) {
        LOG_MSG("ISA8888: CD-ROM: no bridge with ports 250-253 in its list, so no drive");
        return false;
    }
    gone = false;
    if (!ok(isa8888_mke_open(&be, CD_PORT, ver))) {
        LOG_MSG("ISA8888: CD-ROM: no Panasonic drive answers at 250h (a PicoGUS has it in its USB and Sound Blaster modes)");
        gone = true;
        return false;
    }
    while (ok(isa8888_mke_status(&be, CD_PORT, &st)) && !(st & ISA8888_MKE_DISC) && cd_ms() - t0 < CD_WAIT_MS) SDL_Delay(100);
    if (gone || !(st & ISA8888_MKE_DISC)) {
        LOG_MSG("ISA8888: CD-ROM: the drive %s answers, but it has no disc (an .iso on a FAT32 USB stick in the PicoGUS)", ver);
        gone = true;
        return false;
    }
    if ((st & ISA8888_MKE_ERROR) && !ok(isa8888_mke_errors(&be, CD_PORT, &code))) return false;   /* "another disc": this one */
    look_t = cd_ms();
    if (!toc()) {
        LOG_MSG("ISA8888: CD-ROM: the drive does not say what is on the disc");
        return false;
    }
    LOG_MSG("ISA8888: CD-ROM: drive %s, %u data and %u music tracks, %lu sectors = %lu MB", ver, data_tracks, tracks - data_tracks,
            (unsigned long)total, (unsigned long)(total / 512u));
    return true;
}

CDROM_Interface_ISA8888::~CDROM_Interface_ISA8888() {
    /* the bridge may have stopped long ago: ask for it again */
    if (!gone && ISA8888_PortCalls(&be, CD_PORT, CD_PORT + 3u)) (void)isa8888_mke_stop(&be, CD_PORT);
    if (n_read || n_fail)
        LOG_MSG("ISA8888: CD-ROM: %llu sectors read, %llu KB/s, %llu failed", (unsigned long long)n_read,
                (unsigned long long)(n_us ? n_read * 2000000u / n_us : 0), (unsigned long long)n_fail);
}

/* FRAMES_TO_MSF with its results in bytes, as the callers want them */
static void to_msf(uint32_t frames, unsigned char *m, unsigned char *s, unsigned char *f) {
    *f = (unsigned char)(frames % 75u);
    *s = (unsigned char)(frames / 75u % 60u);
    *m = (unsigned char)(frames / 4500u);
}

bool CDROM_Interface_ISA8888::GetAudioTracks(int &stTrack, int &end, TMSF &leadOut) {
    if (!look(false) || !tracks) return false;
    stTrack = 1;
    end = (int)tracks;
    to_msf(total + 150u, &leadOut.min, &leadOut.sec, &leadOut.fr);
    return true;
}

bool CDROM_Interface_ISA8888::GetAudioTrackInfo(int n, TMSF &start, unsigned char &attr) {
    if (!look(false) || n < 1 || n > (int)tracks + 1) return false;
    const bool out = n == (int)tracks + 1;     /* the lead-out, as DOSBox-X's image files have it */
    to_msf((out ? total : track[n - 1].lba) + 150u, &start.min, &start.sec, &start.fr);
    attr = !out && track[n - 1].data ? 0x40 : 0;
    return true;
}

bool CDROM_Interface_ISA8888::GetAudioSub(unsigned char &attr, unsigned char &n, unsigned char &index, TMSF &relPos, TMSF &absPos) {
    uint32_t lba, rel;
    uint8_t t;
    if (!look(false) || !tracks || !ok(isa8888_mke_where(&be, CD_PORT, &t, &lba, &rel)) || t < 1 || t > tracks) return false;
    n = t;
    attr = track[t - 1].data ? 0x40 : 0;
    index = 1;
    to_msf(rel, &relPos.min, &relPos.sec, &relPos.fr);
    to_msf(lba + 150u, &absPos.min, &absPos.sec, &absPos.fr);
    return true;
}

bool CDROM_Interface_ISA8888::GetAudioStatus(bool &playing, bool &pause) {
    playing = pause = false;
    if (!look(false)) return false;
    if (!(st & ISA8888_MKE_PLAYING)) paused = false;
    /* as DOSBox-X's image files: paused music still counts as playing */
    playing = (st & ISA8888_MKE_PLAYING) != 0;
    pause = paused;
    return true;
}

bool CDROM_Interface_ISA8888::GetMediaTrayStatus(bool &mediaPresent, bool &mediaChanged, bool &trayOpen) {
    const bool there = look(false);
    mediaPresent = there && (st & ISA8888_MKE_DISC);
    mediaChanged = changed;
    trayOpen = false;
    changed = false;
    return true;
}

bool CDROM_Interface_ISA8888::PlayAudioSector(unsigned long start, unsigned long len) {
    unsigned i;
    if (!look(true) || !tracks || start >= total) return false;
    for (i = 0; i + 1u < tracks && start >= track[i + 1u].lba; ++i) {}
    if (track[i].data) return false;
    if (!len) return StopAudio();
    if (len > total - start) len = total - start;
    paused = false;
    if (!ok(isa8888_mke_play(&be, CD_PORT, (uint32_t)start, (uint32_t)(start + len)))) return false;
    return look(true);
}

bool CDROM_Interface_ISA8888::PauseAudio(bool resume) {
    if (gone || !ok(isa8888_mke_pause(&be, CD_PORT, resume)) || !look(true)) return false;
    paused = !resume && (st & ISA8888_MKE_PLAYING);
    return true;
}

bool CDROM_Interface_ISA8888::StopAudio(void) {
    paused = false;
    if (gone || !ok(isa8888_mke_stop(&be, CD_PORT))) return false;
    return look(true);
}

/* one sector of 2048 bytes; reads on ahead when the last read ended just before it */
bool CDROM_Interface_ISA8888::sector(uint32_t lba, const uint8_t *&p) {
    unsigned n, i, k;
    if (have_n && lba >= have && lba < have + have_n) { p = buf + (lba - have) * COOKED_SECTOR_SIZE; return true; }
    const uint32_t before = discs;
    if (!look(false) || discs != before || !tracks || lba >= total) return false;
    for (i = 0; i + 1u < tracks && lba >= track[i + 1u].lba; ++i) {}
    if (!track[i].data) return false;
    n = have_n && lba == have + have_n ? (ISA8888_GuestCanRun() ? 2u : CD_AHEAD) : 1;
    if (n > total - lba) n = total - lba;
    if (i + 1u < tracks && n > track[i + 1u].lba - lba) n = track[i + 1u].lba - lba;
    for (k = 0; k < 2; ++k) {
        have_n = 0;
        const uint64_t t0 = be.now_us(be.ctx);
        const int rc = isa8888_mke_read(&be, CD_PORT, lba, n, buf);
        n_us += be.now_us(be.ctx) - t0;
        if (ok(rc)) {
            have = lba;
            have_n = n;
            n_read += n;
            p = buf;
            return true;
        }
        /* an error: perhaps because of another disc; then what was asked for is not on it */
        const uint32_t was = discs;
        if (!look(true) || discs != was || !tracks) { ++n_fail; return false; }
        n = 1;
    }
    ++n_fail;
    LOG_MSG("ISA8888: CD-ROM: sector %lu cannot be read", (unsigned long)lba);
    return false;
}

bool CDROM_Interface_ISA8888::ReadSectorsHost(void *buffer, bool raw, unsigned long first, unsigned long num) {
    uint8_t *d = (uint8_t *)buffer;
    const uint8_t *p;
    if (stale) return false;  /* a file of the disc that is gone */
    for (; num; --num, ++first) {
        const double emu = (double)PIC_FullIndex();
        const uint64_t before = n_read, t0 = gone ? 0 : be.now_us(be.ctx);
        if (!sector((uint32_t)first, p)) return false;
        if (raw) {            /* the drive gives the 2048 bytes only: the frame around them, without its check bytes */
            static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
            unsigned char m, s, f;
            memset(d, 0, RAW_SECTOR_SIZE);
            memcpy(d, sync, 12);
            to_msf(first + 150u, &m, &s, &f);
            d[12] = (uint8_t)(m / 10u * 16u + m % 10u);
            d[13] = (uint8_t)(s / 10u * 16u + s % 10u);
            d[14] = (uint8_t)(f / 10u * 16u + f % 10u);
            d[15] = 1;
            memcpy(d + 16, p, COOKED_SECTOR_SIZE);
            d += RAW_SECTOR_SIZE;
        } else {
            memcpy(d, p, COOKED_SECTOR_SIZE);
            d += COOKED_SECTOR_SIZE;
        }
        /* the drive is between two commands and p is not needed any more */
        if (n_read != before && ISA8888_GuestCanRun())
            ISA8888_GuestCatchUp(emu + (double)(be.now_us(be.ctx) - t0) / 1000.0);
    }
    return true;
}

bool CDROM_Interface_ISA8888::ReadSectors(PhysPt buffer, bool raw, unsigned long first, unsigned long num) {
    uint8_t one[RAW_SECTOR_SIZE];
    const Bitu size = raw ? RAW_SECTOR_SIZE : COOKED_SECTOR_SIZE;
    stale = false;            /* a program that reads sectors itself: it sees the new disc, after one error */
    for (; num; --num, ++first, buffer += (PhysPt)size) {
        if (!ReadSectorsHost(one, raw, first, 1)) return false;
        MEM_BlockWrite(buffer, one, size);
    }
    return true;
}

/* ------------------------------------------------ for dosbox-x-cdrom.patch */

bool ISA8888_IsCdName(const char *path) { return !strcasecmp(path, "ISA8888-CD"); }

CDROM_Interface *ISA8888_NewCdrom(const char *path) { return ISA8888_IsCdName(path) ? new CDROM_Interface_ISA8888 : NULL; }

/* for each lookup of a file: has the disc changed since the last call? */
bool ISA8888_CdOtherDisc(CDROM_Interface *cd) {
    CDROM_Interface_ISA8888 *c = dynamic_cast<CDROM_Interface_ISA8888 *>(cd);
    return c && c->other_disc();
}

/* a disc with music only has no directory, and that is no error */
bool ISA8888_CdAudioOnly(CDROM_Interface *cd) {
    const CDROM_Interface_ISA8888 *c = dynamic_cast<CDROM_Interface_ISA8888 *>(cd);
    return c && c->audio_only();
}

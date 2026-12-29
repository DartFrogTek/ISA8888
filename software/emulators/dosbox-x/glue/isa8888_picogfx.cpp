/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * DOSBox-X glue for a PicoGFX behind the ISA8888 bridge: whatever a DOS program
 * shows also goes to the card's own VGA monitor.
 *
 *     [isa8888]
 *     card   = generic
 *     ports  = 2a0-2af:86a0
 *     screen = picogfx
 *
 * DOSBox-X hands over each picture after it has drawn it.  It becomes 320 pixels
 * wide and up to 240 rows (a wider or taller one loses pixels, the brightest of
 * each group stays, so text keeps its strokes) in 256 colors.  A thread packs
 * what changed since the last one that was sent (picogfx/pgfx_pack.h) and writes
 * it to the card.  The game does not wait: a picture that comes while the card is
 * busy replaces the one that waits.  The thread has the card alone: the guest
 * does not see its ports.
 *
 * To find out what the card was sent: `screen file` keeps the packed pictures
 * (length, LE32, then the bytes: what PGSPEED plays) and a text file next to it
 * says when each one started and ended.  Both are on the disk before the card is
 * used, so they are there after a freeze of the PC.  `screen = record` does the
 * same without touching the card, about as fast as the card would be.
 *
 * Files: isa8888_picogfx.cpp (this), glue/picogfx (from the PicoGFX-ISA
 *        repository, picogfx_isa/common), patches/dosbox-x-screen.patch.
 */
#include <stdio.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
#include <string.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#include "dosbox.h"
#include "logging.h"
#include "vga.h"
#include "video.h"
#include "render.h"
#include "isa8888_bridge.h"
#include "picogfx/pgfx_code.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

enum { R_ID = 0, R_STATUS = 1, R_DATA = 2, R_CONTROL = 3, R_VERSION = 5, R_SPEED = 6, R_BULK = 8 };
/* the wire between the card's two boards: 8 = 12.5 MHz, 6 = 8.3 MHz, 4 = slow (GFX_LINK_KHZ) */
enum { SPEED_FIRST = 8, SPEED_LAST = 4, RESENT_MAX = 10 };
enum { S_BUSY = 1, S_REPLY = 2, S_ERROR = 4, S_ROOM = 8 };
enum { C_RESET = 1, C_SUBMIT = 2, C_ACK = 3, C_WATCH = 4, C_NO_WATCH = 5 };

struct pg_picture {
    uint8_t px[PGFX_W * PGFX_H];
    uint16_t pal[256];
    unsigned rows;
};

/* the DAC's 256 colors as 32-bit pixels, and the way back */
struct pg_colors {
    uint32_t xlat[256];
    struct { uint32_t color; int16_t index; } map[1024];
    bool set; /* these and the picture's pal belong together */
};

/* A picture of 320 pixels a line as DOSBox-X has it. The sender looks its colors
   up, so the emulator has no work for the pictures that are not sent. */
struct pg_raw {
    uint32_t px[PGFX_W * PGFX_H], xlat[256];
    unsigned rows;
    bool blue_low;
};

static struct pg_state {
    isa8888_backend be;
    uint16_t base;
    uint8_t seq;
    /* the emulator's thread */
    pg_picture now;
    pg_colors dac;
    pg_raw *fill;
    uint8_t font[256 * 32], font_map[512]; /* small text */
    unsigned font_lines;
    /* both, under mx */
    std::mutex mx;
    std::condition_variable cv;
    pg_picture next;
    pg_raw *next_raw;
    bool raw; /* next_raw is the one that waits, not next */
    bool waiting, stop, failed;
    unsigned drawn, replaced;
    /* the sender */
    std::thread t;
    pg_picture cur;
    pg_raw *cur_raw;
    pg_colors colors;
    gfx_coder code;
    bool coded; /* daughter firmware v0.9: about a third fewer bytes */
    uint8_t out[PGFX_PACK_MAX];
    unsigned sent, errors, in_row, speed, resent, noisy;
    uint64_t bytes, busy_us, bus_us;
    /* screen file, screen = record */
    FILE *file, *times;
    bool dry;
    uint64_t t_start;
    uint32_t kept;
    bool single, gap, packed; /* screen try */
    char why[80];     /* the last failed picture */
    bool wire;        /* it failed between the two boards */
    uint64_t last_us; /* the card's last access */
    pg_raw raws[3];   /* fill, next_raw and cur_raw take turns */
} *pg;

/* ---- the card, on the sender's thread ---- */

static int pg_rd(unsigned reg) {
    uint8_t v = 0xFF;
    return pg->be.port_read(pg->be.ctx, (uint16_t)(pg->base + reg), &v) ? -1 : v;
}
static bool pg_write(const isa8888_port_op *o, unsigned n) {
    if (pg->be.port_batch && !(pg->single && o->width == 1)) {
        const bool ok = pg->be.port_batch(pg->be.ctx, o, n) == 0;
        if (pg->gap) {
            const uint64_t t0 = pg->be.now_us(pg->be.ctx);
            while (pg->be.now_us(pg->be.ctx) - t0 < 50) {}
        }
        return ok;
    }
    for (; n--; ++o) {
        int rc = 0;
        if (o->width == 1) rc = pg->be.port_write(pg->be.ctx, o->port, (uint8_t)o->value);
        else if (pg->be.port_write32) rc = pg->be.port_write32(pg->be.ctx, o->port, o->value);
        else for (unsigned i = 0; i < 4 && !rc; i++) rc = pg->be.port_write(pg->be.ctx, (uint16_t)(o->port + i), (uint8_t)(o->value >> (8 * i)));
        if (rc) return false;
    }
    return true;
}
static void pg_op(isa8888_port_op *o, unsigned reg, unsigned width, uint32_t v) {
    o->port = (uint16_t)(pg->base + reg);
    o->width = (uint8_t)width;
    o->reserved = 0;
    o->value = v;
}
static bool pg_control(uint8_t v) {
    isa8888_port_op o;
    pg_op(&o, R_CONTROL, 1, v);
    return pg_write(&o, 1);
}
/* wait for one of these status bits: the status, or -1 */
static int pg_wait(unsigned bits) {
    const uint64_t t0 = pg->be.now_us(pg->be.ctx);
    for (;;) {
        const int st = pg_rd(R_STATUS);
        if (st < 0 || st == 0xFF) return -1;
        if (st & (int)bits) return st;
        if (pg->be.now_us(pg->be.ctx) - t0 > 1000000u) return -1;
    }
}
static bool pg_submit(uint8_t opcode, const uint8_t *data, uint8_t n) {
    isa8888_port_op o[GFX_BYTES + 2];
    gfx_packet p;
    gfx_packet_make(&p, GFX_REQ, opcode, ++pg->seq, data, n);
    pg_op(&o[0], R_CONTROL, 1, C_RESET);
    for (unsigned i = 0; i < GFX_BYTES; i++) pg_op(&o[1 + i], R_DATA, 1, p.b[i]);
    pg_op(&o[GFX_BYTES + 1], R_CONTROL, 1, C_SUBMIT);
    return pg_write(o, GFX_BYTES + 2);
}
static bool pg_speed(unsigned v) {
    isa8888_port_op o;
    pg_op(&o, R_SPEED, 1, v);
    pg->speed = v;
    pg->noisy = 0;
    return pg_write(&o, 1) && pg_rd(R_SPEED) == (int)v;
}
/* after damaged data on that wire */
static void pg_slower(void) {
    if (pg->speed <= SPEED_LAST) return;
    pg_speed(pg->speed - 1);
    LOG_MSG("ISA8888: PicoGFX: errors between its two boards, link speed %u from here on", pg->speed);
}
static bool pg_reset(void) {
    const uint64_t t0 = pg->be.now_us(pg->be.ctx);
    do {
        if (!pg_control(C_RESET)) return false;
        const int st = pg_rd(R_STATUS);
        if (st < 0 || st == 0xFF) return false;
        if (!(st & S_BUSY)) return true;
    } while (pg->be.now_us(pg->be.ctx) - t0 < 3000000u);
    return false;
}
/* NULL if this card can do it, else what is missing */
static const char *pg_check(void) {
    gfx_packet r;
    if (pg_rd(R_ID) != 0xD2) return "no PicoGFX answers at these ports (it8888ctl setup, once per boot?)";
    if (pg_rd(R_VERSION) < 5) return "the PicoGUS needs firmware build 8 or later";
    if (!pg_reset() || !pg_submit(GFX_INFO, NULL, 0) || pg_wait(S_REPLY) < 0) return "the card does not answer a command";
    for (unsigned i = 0; i < GFX_BYTES; i++) r.b[i] = (uint8_t)pg_rd(R_DATA);
    pg_control(C_ACK);
    if (!gfx_packet_valid(&r, GFX_RSP) || r.b[1] != GFX_OK) return "the Pico Plus 2 does not answer";
    if (r.b[4] < 5) return "the Pico Plus 2 needs firmware v0.8 or later";
    pg->coded = r.b[4] >= 6 && !pg->packed;
    if (!pg_speed(SPEED_FIRST)) return "its link speed cannot be set";
    pg_control(C_WATCH); /* PicoGUS build 12: says on the monitor where the PC stopped */
    return NULL;
}
/* The picture failed: what the card says about it, for the log. */
static bool pg_fail(const char *what, int st, uint32_t at) {
    int code = -1;
    if (st >= 0 && (st & S_REPLY)) {
        pg_rd(R_DATA);
        code = pg_rd(R_DATA);
    }
    pg->wire = code == GFX_LINK_ERROR || code == GFX_BAD_PACKET;
    snprintf(pg->why, sizeof(pg->why), "%s at byte %u, status %02X, reply %d", what, (unsigned)at, (unsigned)st & 0xFFu, code);
    return false;
}
static bool pg_send(uint32_t n) {
    isa8888_port_op o[GFX_CHUNK_BYTES / 4 + 3]; /* the last frame can end with 3 single bytes: 638 = 159 * 4 + 2 */
    uint8_t d[9] = { 0 }, head[8];
    uint16_t crc = 0xFFFF;
    int st;
    gfx_put32(d, n);
    d[8] = GFX_PACKED;
    if (!pg_submit(GFX_BLOCK, d, 9)) return pg_fail("command not written", -1, 0);
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = n - at < GFX_CHUNK_BYTES ? n - at : GFX_CHUNK_BYTES;
        unsigned c = 0;
        uint32_t i = 0;
        for (; i + 4 <= k; i += 4) pg_op(&o[c++], R_BULK, 4, gfx_u32(pg->out + at + i));
        for (; i < k; i++) pg_op(&o[c++], R_BULK, 1, pg->out[at + i]);
        for (i = 0; i < k; i++) crc = gfx_crc_add(crc, pg->out[at + i]);
        st = pg_wait(S_ROOM | S_REPLY);
        if (st < 0 || (st & S_REPLY)) return pg_fail("no room", st, at);
        if (!pg_write(o, c)) return pg_fail("data not written", -1, at);
        at += k;
    }
    st = pg_wait(S_REPLY);
    if (st < 0 || (st & S_ERROR)) return pg_fail("no good reply", st, n);
    /* the reply starts with the checksum of what reached the card, then the frames it had to send twice */
    for (unsigned i = 0; i < sizeof(head); i++) head[i] = (uint8_t)pg_rd(R_DATA);
    pg->resent += gfx_u16(head + 6);
    pg->noisy += gfx_u16(head + 6);
    if (gfx_u16(head + 4) != crc) return pg_fail("wrong checksum", -1, n);
    return pg_control(C_ACK);
}

/* ---- screen file ---- */

enum { KEEP_MAX = 64u * 1024u * 1024u };

static void pg_commit(FILE *f) {
    fflush(f);
#ifdef _WIN32
    _commit(_fileno(f));
#else
    fsync(fileno(f));
#endif
}
static void pg_time(const char *what, uint32_t n) {
    if (!pg->times) return;
    fprintf(pg->times, "%9.3f ms picture %u %s %u bytes, speed %u, %u frames sent twice\n", (double)(pg->be.now_us(pg->be.ctx) - pg->t_start) / 1000.0,
            pg->sent + pg->errors + 1, what, (unsigned)n, pg->speed, pg->resent);
    pg_commit(pg->times);
}
static void pg_keep(uint32_t n) {
    uint8_t h[4];
    if (!pg->file || pg->kept + n > KEEP_MAX) return;
    gfx_put32(h, n);
    fwrite(h, 1, 4, pg->file);
    fwrite(pg->out, 1, n, pg->file);
    pg_commit(pg->file);
    pg->kept += n + 4;
}
static bool pg_files(const char *name) {
    char t[600];
    if (!name[0]) return true;
    pg->t_start = pg->be.now_us(pg->be.ctx);
    pg->file = fopen(name, "wb");
    snprintf(t, sizeof(t), "%s.txt", name);
    pg->times = fopen(t, "w");
    return pg->file && pg->times;
}
static void pg_close(void) {
    if (pg->file) fclose(pg->file);
    if (pg->times) fclose(pg->times);
}

/* Nothing to send: a status read twice a second. Without one for 3 s the card
   takes the PC for stopped and writes that on its monitor (C_WATCH). */
static void pg_alive(void) {
    const uint64_t t = pg->be.now_us(pg->be.ctx);
    if (pg->dry || t - pg->last_us < 400000u) return;
    pg_rd(R_STATUS);
    pg->last_us = t;
}

/* ---- colors, on both threads ---- */

static uint16_t pg_rgb(unsigned r, unsigned g, unsigned b) { return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); }
static unsigned pg_part(uint32_t c, unsigned shift) { return (c >> shift) & 0xFFu; }
static unsigned pg_light(uint32_t c) { return pg_part(c, 0) + pg_part(c, 8) * 2 + pg_part(c, 16); }

/* The palette index of a 32-bit pixel.  The DAC can have a color twice, and then
   the index that was here before is the best guess. */
static uint8_t pg_index(const pg_colors &t, uint32_t c, uint8_t before) {
    if (t.xlat[before] == c) return before;
    unsigned h = (c * 2654435761u) >> 22;
    for (; t.map[h].index >= 0; h = (h + 1) & 1023u)
        if (t.map[h].color == c) return (uint8_t)t.map[h].index;
    /* not in the DAC (any more): the nearest */
    unsigned best = 0, least = ~0u;
    for (unsigned i = 0; i < 256; i++) {
        unsigned d = 0;
        for (unsigned s = 0; s < 24; s += 8) {
            const int e = (int)pg_part(c, s) - (int)pg_part(t.xlat[i], s);
            d += (unsigned)(e * e);
        }
        if (d < least) { least = d; best = i; }
    }
    return (uint8_t)best;
}
static void pg_dac(pg_colors &t, const uint32_t *xlat, bool blue_low, uint16_t *pal) {
    if (t.set && !memcmp(t.xlat, xlat, sizeof(t.xlat))) return;
    t.set = true;
    memcpy(t.xlat, xlat, sizeof(t.xlat));
    for (unsigned i = 0; i < 1024; i++) t.map[i].index = -1;
    for (unsigned i = 0; i < 256; i++) {
        const uint32_t c = t.xlat[i];
        unsigned h = (c * 2654435761u) >> 22;
        while (t.map[h].index >= 0 && t.map[h].color != c) h = (h + 1) & 1023u;
        if (t.map[h].index < 0) { t.map[h].index = (int16_t)i; t.map[h].color = c; }
        pal[i] = pg_rgb(pg_part(c, blue_low ? 16 : 0), pg_part(c, 8), pg_part(c, blue_low ? 0 : 16));
    }
}

/* cur_raw becomes cur */
static void pg_unraw(void) {
    const pg_raw &r = *pg->cur_raw;
    pg_dac(pg->colors, r.xlat, r.blue_low, pg->cur.pal);
    const unsigned n = r.rows * PGFX_W;
    uint8_t *d = pg->cur.px;
    for (unsigned i = 0; i < n; i++) d[i] = pg_index(pg->colors, r.px[i], d[i]);
    pg->cur.rows = r.rows;
}

static void pg_main(void) {
    bool raw;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(pg->mx);
            while (!pg->waiting && !pg->stop) {
                if (pg->cv.wait_for(l, std::chrono::milliseconds(500)) == std::cv_status::timeout) {
                    l.unlock();
                    pg_alive();
                    l.lock();
                }
            }
            if (pg->stop) return;
            raw = pg->raw;
            if (raw) std::swap(pg->cur_raw, pg->next_raw);
            else {
                pg->cur = pg->next;
                pg->colors.set = false; /* cur.pal is not theirs any more */
            }
            pg->waiting = false;
        }
        const uint64_t t0 = pg->be.now_us(pg->be.ctx);
        if (raw) pg_unraw();
        const unsigned tall = pg->cur.rows != PGFX_H; /* to the full height */
        const uint32_t n = pg->coded ? gfx_code(&pg->code, pg->out, pg->cur.px, pg->cur.pal, pg->cur.rows, tall)
                                     : gfx_pack(&pg->code.k, pg->out, pg->cur.px, pg->cur.pal, pg->cur.rows, tall);
        if (!n) { /* the same picture again: a still screen */
            pg_alive();
            continue;
        }
        const uint64_t t1 = pg->be.now_us(pg->be.ctx);
        pg_keep(n);
        pg_time("starts,", n);
        if (pg->dry) pg->be.sleep_ms(pg->be.ctx, 2 + n / 560); /* 14.6 KB in 28 ms */
        const bool ok = pg->dry || pg_send(n);
        pg_time(ok ? "done," : "FAILED,", n);
        const uint64_t t2 = pg->last_us = pg->be.now_us(pg->be.ctx);
        pg->busy_us += t2 - t0;
        pg->bus_us += t2 - t1;
        if (ok) {
            pg->sent++;
            pg->bytes += n;
            pg->in_row = 0;
            if (pg->noisy >= RESENT_MAX) pg_slower();
            continue;
        }
        pg->errors++;
        pg->code.k.rows = 0; /* the next picture is a whole one */
        if (pg->errors <= 20) LOG_MSG("ISA8888: PicoGFX: picture %u failed: %s", pg->sent + pg->errors, pg->why);
        if (pg_reset() && pg->wire) pg_slower();
        if (++pg->in_row >= 5) { /* it is gone: no more bus accesses */
            std::lock_guard<std::mutex> l(pg->mx);
            pg->failed = true;
            pg_control(C_NO_WATCH);
            return;
        }
        /* what is on the screen may stay there for long: try it again */
        std::lock_guard<std::mutex> l(pg->mx);
        if (!pg->waiting) { pg->next = pg->cur; pg->raw = false; pg->waiting = true; }
    }
}

/* ---- the picture, on the emulator's thread ---- */

/* Text with 80 columns has 4 pixels per character here, too few for DOS's own
   letters. The characters 20h-7Eh have a shape of 3 by 7 pixels for it: one octal
   digit per row, from the top. */
static const uint32_t pg_small[95] = {
    0, 02220200, 05500000, 05757500, 03636200, 05124500, 06675300, 02200000,
    01222100, 04222400, 0525000, 0272000, 0224, 070000, 0200, 01124400,
    07555700, 02622700, 06124700, 06121600, 05571100, 07461600, 03475700, 07124400,
    07575700, 07571600, 0202000, 0200224, 01242100, 0707000, 04212400, 07120200,
    02574300, 02575500, 06565600, 03444300, 06555600, 07464700, 07464400, 03455300,
    05575500, 07222700, 01115200, 05565500, 04444700, 05775500, 06555500, 02555200,
    06564400, 02556300, 06565500, 03421600, 07222200, 05555300, 05552200, 05577500,
    05525500, 05522200, 07124700, 06444600, 04421100, 03111300, 02500000, 07,
    04200000, 0635700, 04655600, 0344300, 01355300, 0356300, 01272200, 0355316,
    04655500, 02022200, 01011152, 04566500, 06222700, 0777500, 0655500, 0255200,
    0655644, 0355311, 0344400, 0363600, 02722300, 0555300, 0557200, 0577700,
    0522500, 0555316, 0736700, 03262300, 02222222, 06232600, 0360000,
};
static unsigned pg_font_hash(const uint8_t *g, unsigned n) {
    unsigned h = 0;
    for (unsigned i = 0; i < n; i++) h = h * 33u + g[i];
    return (h ^ (h >> 9)) & 511u;
}
/* Which character is this shape in DOS's font? 0 = none of ours. */
static unsigned pg_char(const uint8_t *g, unsigned n) {
    for (unsigned h = pg_font_hash(g, n);; h = (h + 1) & 511u) {
        const unsigned c = pg->font_map[h];
        if (!c || !memcmp(pg->font + c * 32u, g, n)) return c;
    }
}
/* The picture is drawn already, every second column lost. Characters that can be
   told from their pixels are drawn again; the rest (lines, blocks, the cursor)
   stays. This way it does not matter how the program made the text. */
static void pg_text(const uint8_t *src, unsigned pitch, unsigned w, unsigned h) {
    const unsigned lines = (unsigned)vga.draw.address_line_total, dots = w / 80;
    if (vga.mode != M_TEXT || (w != 640 && w != 720) || (lines != 14 && lines != 16) || !vga.draw.font_tables[0]) return;
    /* EGA and VGA keep the font in plane 2 of their memory, every fourth byte */
    const uint8_t *font = vga.draw.font_tables[0];
    const unsigned step = font >= vga.draw.font && font < vga.draw.font + sizeof(vga.draw.font) ? 1 : 4;
    bool same = pg->font_lines == lines;
    for (unsigned i = 33 * 32; i < 127 * 32; i++)
        if (pg->font[i] != font[i * step]) { pg->font[i] = font[i * step]; same = false; }
    if (!same) {
        pg->font_lines = lines;
        memset(pg->font_map, 0, sizeof(pg->font_map));
        for (unsigned c = 33; c < 127; c++) {
            if (pg_char(pg->font + c * 32u, lines)) continue;
            unsigned at = pg_font_hash(pg->font + c * 32u, lines);
            while (pg->font_map[at]) at = (at + 1) & 511u;
            pg->font_map[at] = (uint8_t)c;
        }
    }
    for (unsigned y = 0; y + lines <= h; y += lines)
        for (unsigned col = 0; col < 80; col++) {
            const uint32_t *s = (const uint32_t *)(src + y * pitch) + col * dots;
            const uint32_t back = s[0];
            uint32_t ink = back;
            uint8_t g[16];
            bool two = true;
            for (unsigned j = 0; j < lines && two; j++) {
                const uint32_t *p = (const uint32_t *)((const uint8_t *)s + j * pitch);
                unsigned bits = 0;
                for (unsigned i = 0; i < 8; i++) {
                    bits <<= 1;
                    if (p[i] == back) continue;
                    if (ink == back) ink = p[i];
                    if (p[i] != ink) two = false;
                    bits |= 1;
                }
                g[j] = (uint8_t)bits;
            }
            if (!two || ink == back) continue;
            uint32_t fore = ink, paper = back;
            unsigned c = pg_char(g, lines);
            if (!c) { /* its first pixel can be ink */
                for (unsigned j = 0; j < lines; j++) g[j] = (uint8_t)~g[j];
                c = pg_char(g, lines);
                fore = back;
                paper = ink;
            }
            if (!c) continue;
            uint8_t *d = pg->now.px + y / 2 * PGFX_W + col * 4;
            const uint8_t f = pg_index(pg->dac, fore, d[0]), b = pg_index(pg->dac, paper, d[0]);
            uint32_t shape = pg_small[c - 32];
            for (unsigned j = 0; j < lines / 2; j++, d += PGFX_W) {
                const unsigned r = j && j < 8 ? shape >> (3 * (7 - j)) & 7u : 0;
                for (unsigned i = 0; i < 4; i++) d[i] = i < 3 && (r << i & 4u) ? f : b;
            }
        }
}

/* raw: fill is the picture, not now */
static void pg_give(bool raw) {
    {
        std::lock_guard<std::mutex> l(pg->mx);
        if (pg->failed) return;
        pg->drawn++;
        if (pg->waiting) pg->replaced++;
        if (raw) std::swap(pg->fill, pg->next_raw);
        else pg->next = pg->now;
        pg->raw = raw;
        pg->waiting = true;
    }
    pg->cv.notify_one();
}

/* 320 pixels a line, and each line there once or twice: there is no pixel to
   choose, as in most games. False: it is not such a picture. */
static bool pg_plain(const uint8_t *src, unsigned pitch, unsigned rows, unsigned down) {
    pg_raw &r = *pg->fill;
    const size_t n = PGFX_W * sizeof(uint32_t);
    for (unsigned y = 0; y < rows; y++) {
        const uint8_t *s = src + y * down * pitch;
        if (down == 2 && memcmp(s, s + pitch, n)) return false;
        memcpy(r.px + y * PGFX_W, s, n);
    }
    memcpy(r.xlat, vga.dac.xlat32, sizeof(r.xlat));
    r.rows = rows;
    r.blue_low = GFX_Bshift == 0;
    return true;
}

/* patches/dosbox-x-screen.patch: RENDER_EndUpdate, after a whole picture */
void ISA8888_Screen(const uint8_t *src, unsigned pitch) {
    if (!pg || !src) return;
    const unsigned w = (unsigned)render.src.width, h = (unsigned)render.src.height, bpp = (unsigned)render.src.bpp;
    if (w < PGFX_W || !h) return;
    const unsigned down = (h + PGFX_H - 1) / PGFX_H, rows = h / down;
    const bool direct = vga.mode == M_LIN15 || vga.mode == M_LIN16 || vga.mode == M_LIN24 || vga.mode == M_LIN32;
    if (w == PGFX_W && bpp == 32 && !direct && vga.mode != M_TEXT && down <= 2 && pg_plain(src, pitch, rows, down)) {
        pg_give(true);
        return;
    }
    if (bpp == 32 && !direct) pg_dac(pg->dac, vga.dac.xlat32, GFX_Bshift == 0, pg->now.pal);
    else {
        pg->dac.set = false;
        for (unsigned i = 0; i < 256; i++)
            pg->now.pal[i] = bpp == 8 ? pg_rgb(render.pal.rgb[i].red, render.pal.rgb[i].green, render.pal.rgb[i].blue)
                                      : pg_rgb((i >> 5) * 36, ((i >> 2) & 7) * 36, (i & 3) * 85);
    }
    const bool blue_low = GFX_Bshift == 0;
    uint8_t *d = pg->now.px;
    for (unsigned y = 0; y < rows; y++) {
        for (unsigned x = 0; x < PGFX_W; x++, d++) {
            const unsigned x0 = x * w / PGFX_W, x1 = (x + 1) * w / PGFX_W;
            unsigned light = 0;
            uint32_t pick = 0;
            bool any = false;
            for (unsigned j = 0; j < down; j++) {
                const uint8_t *s = src + (y * down + j) * pitch;
                for (unsigned i = x0; i < x1; i++) {
                    uint32_t c, l;
                    if (bpp == 8) { c = s[i]; l = render.pal.rgb[c].red + render.pal.rgb[c].green * 2u + render.pal.rgb[c].blue; }
                    else if (bpp == 32) { c = ((const uint32_t *)s)[i]; l = pg_light(c); }
                    else {
                        const unsigned v = ((const uint16_t *)s)[i];
                        const unsigned r = bpp == 15 ? v >> 10 & 31 : v >> 11, g = bpp == 15 ? v >> 5 & 31 : v >> 6 & 31, b = v & 31;
                        c = r << 19 | g << 11 | b << 3;
                        l = pg_light(c);
                    }
                    if (!any || l > light) { any = true; light = l; pick = c; }
                }
            }
            if (bpp == 8) *d = (uint8_t)pick;
            else if (bpp == 32 && !direct) *d = pg_index(pg->dac, pick, *d);
            else {
                const bool low = bpp != 32 || blue_low;
                *d = (uint8_t)((pg_part(pick, low ? 16 : 0) >> 5) << 5 | (pg_part(pick, 8) >> 5) << 2 | pg_part(pick, low ? 0 : 16) >> 6);
            }
        }
    }
    if (bpp == 32 && !direct && down == 2) pg_text(src, pitch, w, h);
    pg->now.rows = rows;
    pg_give(false);
}

/* screen try = pin: the sender on the last logical processor, and the emulator
   (this thread) kept off the last two, which are one core with Hyper-Threading. */
static bool pg_pin(void) {
#ifdef _WIN32
    DWORD_PTR all = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &all, &sys)) return false;
    unsigned n = 0;
    while (n < sizeof(all) * 8 && (all >> n & 1u)) n++;
    if (n < 4 || (n < sizeof(all) * 8 && all >> n)) return false; /* too few, or gaps */
    const DWORD_PTR last = (DWORD_PTR)1 << (n - 1);
    return SetThreadAffinityMask((HANDLE)pg->t.native_handle(), last) &&
           SetThreadAffinityMask(GetCurrentThread(), all & ~(last | last >> 1));
#else
    return false;
#endif
}

/* ---- for isa8888.cpp ---- */

bool isa8888_picogfx_start(const isa8888_backend *be, uint16_t base, bool dry, const char *file, const char *tries) {
    pg = new pg_state();
    pg->fill = &pg->raws[0];
    pg->next_raw = &pg->raws[1];
    pg->cur_raw = &pg->raws[2];
    pg->be = *be;
    pg->base = base;
    pg->dry = dry;
    pg->single = strstr(tries, "single") != NULL;
    pg->gap = strstr(tries, "gap") != NULL;
    pg->packed = strstr(tries, "packed") != NULL;
    pg->coded = !pg->packed; /* record: as for the newest card */
    const char *why = pg_files(file) ? (dry ? NULL : pg_check()) : "screen file cannot be written";
    if (!why) {
        try { pg->t = std::thread(pg_main); } catch (...) { why = "no thread for it"; }
    }
    if (why) {
        LOG_MSG("ISA8888: screen = picogfx is off: %s", why);
        pg_close();
        delete pg;
        pg = NULL;
        return false;
    }
    const bool pin = strstr(tries, "pin") != NULL && pg_pin();
    if (tries[0]) LOG_MSG("ISA8888: PicoGFX: screen try: single %d, gap %d, pin %d, packed %d", pg->single, pg->gap, pin, pg->packed);
    if (dry) LOG_MSG("ISA8888: PicoGFX: recording only, nothing goes to the card");
    else LOG_MSG("ISA8888: the PicoGFX at %04X shows this screen, %s%s", base, pg->coded ? "coded" : "packed (Pico Plus 2 firmware v0.9 is faster)", be->port_batch ? "" : " (slowly: this it8888vdma has no PORT_BATCH)");
    return true;
}
void isa8888_picogfx_stop(void) {
    if (!pg) return;
    {
        std::lock_guard<std::mutex> l(pg->mx);
        pg->stop = true;
    }
    pg->cv.notify_one();
    pg->t.join();
    if (!pg->dry) pg_control(C_NO_WATCH);
    pg_close();
    if (pg->failed) LOG_MSG("ISA8888: PicoGFX: it stopped answering, so nothing more was sent");
    if (pg->sent)
        LOG_MSG("ISA8888: PicoGFX: %u pictures drawn, %u sent, %u replaced by a newer one, %u errors, %u frames sent twice, link speed %u; %u bytes and %.1f ms each (%.1f ms of it on the bus), so up to %.0f a second",
                pg->drawn, pg->sent, pg->replaced, pg->errors, pg->resent, pg->speed, (unsigned)(pg->bytes / pg->sent), (double)pg->busy_us / 1000.0 / pg->sent,
                (double)pg->bus_us / 1000.0 / pg->sent, 1e6 * pg->sent / (double)(pg->busy_us ? pg->busy_us : 1));
    delete pg;
    pg = NULL;
}

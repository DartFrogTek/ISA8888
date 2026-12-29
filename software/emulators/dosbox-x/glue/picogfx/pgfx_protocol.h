/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PICOGFX_PROTOCOL_H
#define PICOGFX_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define PGFX_W 320u
#define PGFX_H 240u
#define GFX_BYTES 32u
#define GFX_PAYLOAD 26u
#define GFX_REQ 0xa5u
#define GFX_RSP 0x5au
#define GFX_VERSION 6u
enum { GFX_NOP=0, GFX_INFO=1, GFX_CLEAR=2, GFX_RECT=3, GFX_PIXELS=4, GFX_PATTERN=5, GFX_CLEAR565=6, GFX_RECT565=7, GFX_LINE565=8, GFX_TRI565=9, GFX_TEXT565=10, GFX_PIXELS565=11, GFX_ECHO=12, GFX_BLOCK=13, GFX_CHUNK=14 };
enum { GFX_OK=0, GFX_BAD_PACKET=1, GFX_BAD_OPCODE=2, GFX_BAD_LENGTH=3, GFX_BAD_COORD=4, GFX_BAD_IMAGE=5, GFX_FLASH_FAILED=6, GFX_LINK_ERROR=0xf0 };
/* Answered by the PicoGUS itself, never sent to the daughter. */
enum { GFX_HOST_INFO=0xf0, GFX_FW_BEGIN=0xf1, GFX_FW_DATA=0xf2, GFX_FW_WRITE=0xf3 };
#define GFX_HOST_BUILD 12u /* PicoGUS firmware; raise it with every change to host/ */
/* Code that has to run from RAM on the boards */
#ifdef PGFX_IN_RAM
#define PGFX_FAST(f) __attribute__((noinline,section(".time_critical." #f))) f
#else
#define PGFX_FAST(f) f
#endif
/* A block of pixels. The PC sends GFX_BLOCK (x,y,w,h LE16, format) and then the
 * pixels as plain bytes. The PicoGUS cuts them into frames: a GFX_CHUNK packet
 * (the same nine bytes, 0, offset LE32, count LE16), the bytes, one CRC word. */
#define GFX_CHUNK_BYTES 640u
#define GFX_FRAME_WORDS (GFX_BYTES/4+GFX_CHUNK_BYTES/4+1)
enum { GFX_RGB565=0, GFX_RGB332=1, GFX_PACKED=2 };
/* GFX_PACKED: no pixels but operations on the 256-color screen (pgfx_screen.h).
 * Its GFX_BLOCK has the length LE32 in place of x and y. A frame of 640 bytes
 * is whole operations and stands alone. 0-3f are one byte; above, the low five
 * bits are the length, and 31 takes one more byte in the last three. */
enum { GFX_OP_END=0, GFX_OP_SEEK=1, GFX_OP_SCREEN=2, GFX_OP_PALETTE=3, GFX_OP_SHOW=4, GFX_OP_TABLE=5, GFX_OP_CODED=6,
       GFX_OP_SKIP=0x40, GFX_OP_SKIPL=0x60, GFX_OP_COPY=0x80, GFX_OP_RUN=0xa0, GFX_OP_ABOVE=0xc0, GFX_OP_MATCH=0xe0 };
/* Version 6: after GFX_OP_CODED the rest of the frame is a stream of bits, first bit
 * on top, in three Huffman codes that GFX_OP_TABLE has set: symbols (a pixel, or
 * what to do with how many), and for a match the rows and pixels back. */
enum { GFX_CODE_SKIP=0, GFX_CODE_RUN=1, GFX_CODE_ABOVE=2, GFX_CODE_MATCH=3,
       GFX_CODE_END=256+4*32, GFX_CODE_SYMBOLS=GFX_CODE_END+1, GFX_CODE_BACK=32,
       GFX_CODE_BITS=12, GFX_CODE_BACK_BITS=9, GFX_CODE_LENGTHS=GFX_CODE_SYMBOLS+2*GFX_CODE_BACK };
/* the least number of pixels of each; the symbol holds how many more */
static inline unsigned gfx_code_least(unsigned what) { return what==GFX_CODE_MATCH?3:what==GFX_CODE_RUN?2:1; }
/* A number v<65536 is a class of 0-31 and then gfx_code_more(class) more bits. */
static inline unsigned gfx_code_more(unsigned c) { return c<4?0:c/2-1; }
static inline unsigned gfx_code_first(unsigned c) { return c<2?c:(2u|(c&1u))<<(c/2-1); }
typedef struct { uint8_t b[GFX_BYTES]; } gfx_packet;
typedef struct { uint16_t pix[PGFX_W*PGFX_H]; } gfx_surface;
static inline uint16_t gfx_u16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1]<<8)); }
static inline void gfx_put16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static inline void gfx_put32(uint8_t *p, uint32_t v) { gfx_put16(p,(uint16_t)v); gfx_put16(p+2,(uint16_t)(v>>16)); }
static inline uint32_t gfx_u32(const uint8_t *p) { return gfx_u16(p) | ((uint32_t)gfx_u16(p+2)<<16); }
static inline uint16_t gfx_crc_add(uint16_t c, uint8_t v) {
    static const uint16_t t[16]={0x0000,0x1021,0x2042,0x3063,0x4084,0x50a5,0x60c6,0x70e7,
                                 0x8108,0x9129,0xa14a,0xb16b,0xc18c,0xd1ad,0xe1ce,0xf1ef};
    c=(uint16_t)((c<<4)^t[(c>>12)^(v>>4)]);
    return (uint16_t)((c<<4)^t[(c>>12)^(v&15)]);
}
static inline uint16_t gfx_crc(const uint8_t *p, size_t n) {
    uint16_t c=0xffff;
    while(n--)c=gfx_crc_add(c,*p++);
    return c;
}
/* Byte i of words that hold the first byte in their top bits (see gfx_word). */
static inline uint8_t gfx_word_byte(const uint32_t *w, unsigned i) { return ((const uint8_t *)w)[i^3]; }
static inline uint32_t gfx_crc_word(const uint32_t *w, unsigned n) {
    uint16_t c=0xffff;
    for(unsigned i=0;i<n;i++)c=gfx_crc_add(c,gfx_word_byte(w,i));
    return ((uint32_t)c<<16)|(uint16_t)~c;
}
static inline void gfx_packet_make(gfx_packet *p,uint8_t magic,uint8_t code,uint8_t seq,const uint8_t *data,uint8_t len) {
    memset(p,0,sizeof *p); p->b[0]=magic; p->b[1]=code; p->b[2]=seq;
    if(len>GFX_PAYLOAD) len=0;
    p->b[3]=len; if(len && data) memcpy(p->b+4,data,len);
    gfx_put16(p->b+30,gfx_crc(p->b,30));
}
/* Frames cross the link as eight words, first byte in the top bits. */
static inline uint32_t gfx_word(const gfx_packet *p,unsigned i) {
    const uint8_t *b=p->b+4*i;
    return ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
}
static inline void gfx_put_word(gfx_packet *p,unsigned i,uint32_t w) {
    uint8_t *b=p->b+4*i;
    b[0]=(uint8_t)(w>>24);b[1]=(uint8_t)(w>>16);b[2]=(uint8_t)(w>>8);b[3]=(uint8_t)w;
}
static inline int gfx_packet_valid(const gfx_packet *p,uint8_t magic) {
    return p->b[0]==magic && p->b[3]<=GFX_PAYLOAD && gfx_u16(p->b+30)==gfx_crc(p->b,30);
}
/* Bytes that follow a GFX_BLOCK with this payload */
static inline uint32_t gfx_block_bytes(const uint8_t *p) {
    if(p[8]==GFX_PACKED)return gfx_u32(p);
    return (uint32_t)gfx_u16(p+4)*gfx_u16(p+6)*(p[8]==GFX_RGB565?2u:1u);
}
void gfx_draw_pattern(gfx_surface *s);
void gfx_execute(gfx_surface *s,const gfx_packet *req,gfx_packet *rsp);
/* A frame longer than one packet. y0..y1-1 are the rows it changed; a packed
 * one writes to out itself. */
struct gfx_screen;
void gfx_execute_chunk(gfx_surface *s,struct gfx_screen *v,uint32_t *out,const uint32_t *w,unsigned words,gfx_packet *rsp,unsigned *y0,unsigned *y1);
/* Is this an undamaged part of a packed picture, and not the last one? Then rsp
 * is its answer: what can still be wrong with it comes with a later frame. */
int gfx_chunk_early(const uint32_t *w,unsigned words,gfx_packet *rsp);
void gfx_crc_start(void); /* its table; before two cores need it */
/* Rows y0..y1-1 that a command which returned GFX_OK can have changed. */
void gfx_dirty_rows(const gfx_packet *req,unsigned *y0,unsigned *y1);
#endif

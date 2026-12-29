/* SPDX-License-Identifier: GPL-2.0-or-later
 * The PC's side of a packed block: turns a 256-color picture, and what the card
 * shows now, into operations for common/pgfx_screen.c. C and C++, 32-bit or more. */
#ifndef PGFX_PACK_H
#define PGFX_PACK_H
#include <stdint.h>
#include <string.h>
#include "pgfx_protocol.h"
#define PGFX_PACK_MAX (100u*1024u)       /* bytes that one picture can need */
typedef struct {
    uint8_t shown[PGFX_W*PGFX_H];        /* what the card has */
    uint16_t pal[256];
    unsigned rows,stretch;               /* rows 0: the card has nothing of ours */
    uint32_t last[8192];                 /* where four such bytes were last seen, plus 1 */
    uint8_t *out;
    uint32_t n,at;                       /* bytes written; the card's position */
} gfx_packer;

static inline void gfx_pack_room(gfx_packer *k,unsigned need){
    uint32_t used=k->n%GFX_CHUNK_BYTES;
    if(used+need>GFX_CHUNK_BYTES){
        while(k->n%GFX_CHUNK_BYTES)k->out[k->n++]=GFX_OP_END;
        used=0;
    }
    if(!used){ /* each frame says where it starts */
        k->out[k->n++]=GFX_OP_SEEK;
        k->out[k->n++]=(uint8_t)k->at;k->out[k->n++]=(uint8_t)(k->at>>8);k->out[k->n++]=(uint8_t)(k->at>>16);
    }
}
static inline void gfx_pack_copy(gfx_packer *k,const uint8_t *p,uint32_t n){
    while(n){
        uint32_t c=n<32?n:32,left;
        gfx_pack_room(k,2);
        left=GFX_CHUNK_BYTES-k->n%GFX_CHUNK_BYTES-1;
        if(c>left)c=left;
        k->out[k->n++]=(uint8_t)(GFX_OP_COPY|(c-1));
        memcpy(k->out+k->n,p+k->at,c);
        k->n+=c;k->at+=c;n-=c;
    }
}
static inline uint32_t gfx_pack_same(const uint8_t *a,const uint8_t *b,uint32_t max){
    uint32_t n=0;
    while(n<max&&a[n]==b[n])n++;
    return n;
}
static inline void gfx_pack_op(gfx_packer *k,unsigned op,uint32_t len,unsigned least){
    len-=least;
    if(len<31)k->out[k->n++]=(uint8_t)(op|len);
    else{k->out[k->n++]=(uint8_t)(op|31);k->out[k->n++]=(uint8_t)(len-31);}
}
static inline unsigned gfx_pack_hash(const uint8_t *p){
    uint32_t v=p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
    return (v*2654435761u)>>19;
}
/* The start of a picture: the screen, if the card has none of ours, and the
 * palette. Nonzero if there was something. */
static inline int gfx_pack_begin(gfx_packer *k,uint8_t *out,const uint16_t *pal,unsigned rows,unsigned stretch){
    unsigned i;
    int fresh=k->rows!=rows||k->stretch!=stretch,paled=0;
    k->out=out;k->n=0;k->at=0;
    if(fresh){
        gfx_pack_room(k,3);
        out[k->n++]=GFX_OP_SCREEN;out[k->n++]=(uint8_t)rows;out[k->n++]=(uint8_t)stretch;
        memset(k->shown,0,sizeof k->shown);memset(k->pal,0,sizeof k->pal);
        k->rows=rows;k->stretch=stretch;
    }
    for(i=0;i<256;){
        unsigned c,j;
        if(pal[i]==k->pal[i]){i++;continue;}
        for(c=1;i+c<256&&c<200&&(pal[i+c]!=k->pal[i+c]||(i+c+1<256&&pal[i+c+1]!=k->pal[i+c+1]));)c++;
        gfx_pack_room(k,3+2*c);
        out[k->n++]=GFX_OP_PALETTE;out[k->n++]=(uint8_t)i;out[k->n++]=(uint8_t)(c-1);
        for(j=0;j<c;j++,k->n+=2)gfx_put16(out+k->n,pal[i+j]);
        i+=c;paled=1;
    }
    memcpy(k->pal,pal,sizeof k->pal);
    if(paled){gfx_pack_room(k,1);out[k->n++]=GFX_OP_SHOW;}
    return fresh||paled;
}
/* Writes to out (PGFX_PACK_MAX bytes) what takes the card to this picture and
 * returns the length, 0 if it shows it already. Send it as a GFX_PACKED block;
 * if that fails set rows to 0, and the next picture is a whole one. */
static inline uint32_t gfx_pack(gfx_packer *k,uint8_t *out,const uint8_t *px,const uint16_t *pal,unsigned rows,unsigned stretch){
    const uint32_t end=(uint32_t)rows*PGFX_W;
    uint32_t lit=0,at,i;
    if(!gfx_pack_begin(k,out,pal,rows,stretch)&&!memcmp(px,k->shown,end))return 0;
    memset(k->last,0,sizeof k->last);
    for(at=0;at<end;){
        const uint8_t *p=px+at;
        uint32_t max=end-at,best=0,len,from=0,m;
        int gain=lit?1:0,g;               /* what to beat: ending a COPY costs a byte */
        unsigned op=GFX_OP_COPY;
        len=gfx_pack_same(p,k->shown+at,max<8192?max:8192);
        g=(int)len-(len>32?2:1);
        if(g>gain){gain=g;best=len;op=GFX_OP_SKIP;}
        if(op!=GFX_OP_SKIP||best<64){
            m=max<280?max:280;
            if(at>=PGFX_W){
                len=gfx_pack_same(p,p-PGFX_W,m);
                g=(int)len-(len>32?2:1);
                if(len>1&&g>gain){gain=g;best=len;op=GFX_OP_ABOVE;}
            }
            for(len=1;len<m&&p[len]==p[0];)len++;
            g=(int)len-(len>33?3:2);
            if(len>2&&g>gain){gain=g;best=len;op=GFX_OP_RUN;}
            if(max>=4){
                uint32_t h=k->last[gfx_pack_hash(p)];
                if(h&&at-(h-1)<65536u){
                    len=gfx_pack_same(p,px+h-1,m);
                    g=(int)len-(len>34?4:3);
                    if(len>3&&g>gain){gain=g;best=len;op=GFX_OP_MATCH;from=at-(h-1);}
                }
            }
        }
        if(op==GFX_OP_COPY){
            if(max>=4)k->last[gfx_pack_hash(p)]=at+1;
            lit++;at++;continue;
        }
        if(lit){gfx_pack_copy(k,px,lit);lit=0;}
        if(op==GFX_OP_SKIP&&at+best==end)break;
        gfx_pack_room(k,4);
        if(op==GFX_OP_SKIP){
            if(best>32){out[k->n++]=(uint8_t)(GFX_OP_SKIPL|((best-1)>>8));out[k->n++]=(uint8_t)(best-1);}
            else out[k->n++]=(uint8_t)(GFX_OP_SKIP|(best-1));
        }else if(op==GFX_OP_ABOVE)gfx_pack_op(k,op,best,2);
        else if(op==GFX_OP_RUN){gfx_pack_op(k,op,best,3);out[k->n++]=p[0];}
        else{gfx_pack_op(k,op,best,4);gfx_put16(out+k->n,(uint16_t)from);k->n+=2;}
        for(i=0;i<best&&at+i+4<=end;i++)k->last[gfx_pack_hash(p+i)]=at+i+1;
        at+=best;k->at=at;
    }
    if(lit)gfx_pack_copy(k,px,lit);
    memcpy(k->shown,px,end);
    return k->n;
}
#endif

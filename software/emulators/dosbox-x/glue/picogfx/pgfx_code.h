/* SPDX-License-Identifier: GPL-2.0-or-later
 * The PC's side of a packed block for a card with protocol version 6: as
 * pgfx_pack.h, but the operations are Huffman coded, about half the bytes. */
#ifndef PGFX_CODE_H
#define PGFX_CODE_H
#include "pgfx_pack.h"
typedef struct { uint8_t len[GFX_CODE_LENGTHS]; uint16_t code[GFX_CODE_LENGTHS]; } gfx_codes;
typedef struct { uint32_t many; uint16_t back; uint8_t what,pixel; } gfx_token; /* what 4: a pixel */
typedef struct {
    gfx_packer k;                        /* shown, pal, rows, stretch, out, n, at */
    gfx_codes now;                       /* what the card has */
    int set;                             /* it has one */
    uint32_t seen[GFX_CODE_LENGTHS];     /* how often lately */
    int32_t last[8192],before[PGFX_W*PGFX_H]; /* places with the same four pixels */
    gfx_token token[PGFX_W*PGFX_H+1];
    uint32_t bit;                        /* in the frame, 0: no coded bits yet */
} gfx_coder;
enum { GFX_TOKEN_PIXEL=4, GFX_CODE_TRIES=8 };

static inline unsigned gfx_code_class(uint32_t v){
    unsigned b=1;
    if(v<2)return v;
    while(v>>(b+1))b++;
    return 2*b+((v>>(b-1))&1);
}
/* how far back: rows, and pixels as 0,1,-1,2,-2... */
static inline void gfx_code_back(uint32_t from,unsigned *rows,unsigned *pixels){
    int x;
    *rows=(from+PGFX_W/2-1)/PGFX_W;
    x=(int)from-(int)(*rows*PGFX_W);
    *pixels=(unsigned)(x>0?2*x-1:-2*x);
}
/* Huffman code lengths of at most most bits, 0 for what is never used */
static inline void gfx_code_lengths(const uint32_t *often,unsigned n,unsigned most,uint8_t *len){
    uint32_t f[2*GFX_CODE_SYMBOLS],room=0;
    uint16_t up[2*GFX_CODE_SYMBOLS],s[GFX_CODE_SYMBOLS];
    unsigned m=0,i,j,a,b,c;
    memset(len,0,n);
    for(i=0;i<n;i++)if(often[i]){ /* sorted, the rarest first */
        for(j=m++;j&&often[s[j-1]]>often[i];j--)s[j]=s[j-1];
        s[j]=(uint16_t)i;
    }
    if(!m)return;
    if(m==1){len[s[0]]=1;return;}
    for(i=0;i<m;i++)f[i]=often[s[i]];
    for(a=0,b=c=m;c<2*m-1;c++){ /* two queues: the symbols, and the pairs made so far */
        uint32_t sum=0;
        for(i=0;i<2;i++){
            j=a<m&&(b==c||f[a]<=f[b])?a++:b++;
            sum+=f[j];up[j]=(uint16_t)c;
        }
        f[c]=sum;
    }
    f[2*m-2]=0;
    for(i=2*m-2;i--;)f[i]=f[up[i]]+1;
    for(i=0;i<m;i++){
        len[s[i]]=(uint8_t)(f[i]>most?most:f[i]);
        room+=1u<<(most-len[s[i]]);
    }
    while(room>1u<<most){ /* too many short ones now: make the longest that can grow longer */
        for(i=m,j=0,c=0;i--;)if(len[s[i]]<most&&len[s[i]]>=c){c=len[s[i]];j=i;}
        len[s[j]]++;room-=1u<<(most-len[s[j]]);
    }
}
static inline void gfx_code_numbers(gfx_codes *c){
    static const unsigned from[4]={0,GFX_CODE_SYMBOLS,GFX_CODE_SYMBOLS+GFX_CODE_BACK,GFX_CODE_LENGTHS};
    unsigned t,l,i;
    for(t=0;t<3;t++){
        unsigned next=0;
        for(l=1;l<=GFX_CODE_BITS;l++,next<<=1)
            for(i=from[t];i<from[t+1];i++)if(c->len[i]==l)c->code[i]=(uint16_t)next++;
    }
}
/* the lengths as GFX_OP_TABLE has them: returns the bytes */
static inline unsigned gfx_code_table(const uint8_t *len,uint8_t *out){
    unsigned n=0,i=0,j;
    uint8_t h[2*GFX_CODE_LENGTHS];
    while(i<GFX_CODE_LENGTHS){
        h[n++]=len[i];
        if(len[i++])continue;
        for(j=0;j<15&&i<GFX_CODE_LENGTHS&&!len[i];j++)i++;
        h[n++]=(uint8_t)j;
    }
    if(n&1)h[n++]=0;
    for(i=0;i<n;i+=2)out[i/2]=(uint8_t)(h[i]<<4|h[i+1]);
    return n/2;
}
static inline void gfx_code_bits(gfx_coder *c,uint32_t v,unsigned n){
    uint8_t *f=c->k.out+c->k.n;
    while(n){
        unsigned free=8-c->bit%8,m=n<free?n:free;
        f[c->bit/8]=(uint8_t)(f[c->bit/8]|((v>>(n-m))&((1u<<m)-1))<<(free-m));
        c->bit+=m;n-=m;
    }
}
static inline void gfx_code_end(gfx_coder *c,int whole){
    if(!c->bit)return;
    gfx_code_bits(c,c->now.code[GFX_CODE_END],c->now.len[GFX_CODE_END]);
    c->k.n+=(c->bit+7)/8;c->bit=0;
    while(whole&&c->k.n%GFX_CHUNK_BYTES)c->k.out[c->k.n++]=GFX_OP_END;
}
static inline unsigned gfx_code_symbol(unsigned what,uint32_t many){
    return 256+32*what+gfx_code_class(many-gfx_code_least(what));
}
static inline unsigned gfx_code_price(const uint8_t *len,unsigned what,uint32_t many){
    unsigned s=gfx_code_symbol(what,many),l=len[s];
    return (l?l:(unsigned)GFX_CODE_BITS)+gfx_code_more((s-256)%32);
}
static inline unsigned gfx_code_price_back(const uint8_t *len,uint32_t from){
    unsigned r,x,a,b;
    gfx_code_back(from,&r,&x);
    r=gfx_code_class(r);x=gfx_code_class(x);
    a=len[GFX_CODE_SYMBOLS+r];b=len[GFX_CODE_SYMBOLS+GFX_CODE_BACK+x];
    return (a?a:(unsigned)GFX_CODE_BACK_BITS)+(b?b:(unsigned)GFX_CODE_BACK_BITS)+gfx_code_more(r)+gfx_code_more(x);
}
/* As gfx_pack: what takes the card to this picture, its length, 0 for nothing to do. */
static inline uint32_t gfx_code(gfx_coder *c,uint8_t *out,const uint8_t *px,const uint16_t *pal,unsigned rows,unsigned stretch){
    static const unsigned part[4]={0,GFX_CODE_SYMBOLS,GFX_CODE_SYMBOLS+GFX_CODE_BACK,GFX_CODE_LENGTHS};
    gfx_packer *k=&c->k;
    const uint32_t end=(uint32_t)rows*PGFX_W;
    const int fresh=k->rows!=rows||k->stretch!=stretch;
    uint32_t often[GFX_CODE_LENGTHS],at,i,n=0,old,fit;
    const uint8_t *len=c->now.len;
    gfx_codes next;
    uint8_t table[GFX_CODE_LENGTHS];
    unsigned t,size;
    /* the start, the palette and what a changed one needs are not coded */
    if(fresh)c->set=0;
    i=gfx_pack_begin(k,out,pal,rows,stretch);
    if(!i&&!memcmp(px,k->shown,end))return 0;
    if(!c->set){memset(&c->now,0,sizeof c->now);memset(c->seen,0,sizeof c->seen);}
    memset(often,0,sizeof often);
    memset(c->last,-1,sizeof c->last);
    for(at=0;at<end;){
        const uint8_t *p=px+at;
        const uint32_t max=end-at<65536u?end-at:65536u; /* what a class can say */
        uint32_t m,best=1,from=0,j;
        unsigned what=GFX_TOKEN_PIXEL,price=len[p[0]]?len[p[0]]:c->set?(unsigned)GFX_CODE_BITS:7u,cost;
        gfx_token *q=c->token+n;
        /* the lowest price per pixel */
#define GFX_TRY(w,more) do{cost=gfx_code_price(len,w,m)+(more);if(cost*best<price*m){price=cost;best=m;what=w;}}while(0)
        m=gfx_pack_same(p,k->shown+at,max);
        if(m)GFX_TRY(GFX_CODE_SKIP,0);
        if(m==end-at){at=end;break;}
        if(what!=GFX_CODE_SKIP||m<64){
            if(at>=PGFX_W&&(m=gfx_pack_same(p,p-PGFX_W,max))!=0)GFX_TRY(GFX_CODE_ABOVE,0);
            if(at&&(m=gfx_pack_same(p,p-1,max))>1)GFX_TRY(GFX_CODE_RUN,0);
            if(max>=4){
                int32_t h=c->last[gfx_pack_hash(p)];
                for(j=0;j<GFX_CODE_TRIES&&h>=0&&at-(uint32_t)h<65536u;j++,h=c->before[h]){
                    m=gfx_pack_same(p,px+h,max);
                    if(m>=3){
                        cost=gfx_code_price(len,GFX_CODE_MATCH,m)+gfx_code_price_back(len,at-(uint32_t)h);
                        if(cost*best<price*m){price=cost;best=m;what=GFX_CODE_MATCH;from=at-(uint32_t)h;}
                    }
                }
            }
        }
#undef GFX_TRY
        q->many=best;q->back=(uint16_t)from;q->what=(uint8_t)what;q->pixel=p[0];n++;
        if(what==GFX_TOKEN_PIXEL)often[p[0]]++;
        else often[gfx_code_symbol(what,best)]++;
        if(what==GFX_CODE_MATCH){
            unsigned r,x;
            gfx_code_back(from,&r,&x);
            often[GFX_CODE_SYMBOLS+gfx_code_class(r)]++;often[GFX_CODE_SYMBOLS+GFX_CODE_BACK+gfx_code_class(x)]++;
        }
        for(i=0;i<best&&at+i+4<=end;i++){
            unsigned h=gfx_pack_hash(p+i);
            c->before[at+i]=c->last[h];c->last[h]=(int32_t)(at+i);
        }
        at+=best;
    }
    often[GFX_CODE_END]+=n/600+1;
    /* a new table, if that takes fewer bits with its own */
    for(i=0;i<GFX_CODE_LENGTHS;i++)c->seen[i]=(c->seen[i]+1)/2+often[i]*4;
    for(t=0;t<3;t++)gfx_code_lengths(c->seen+part[t],part[t+1]-part[t],t?GFX_CODE_BACK_BITS:GFX_CODE_BITS,next.len+part[t]);
    size=gfx_code_table(next.len,table);
    old=c->set?0:~0u;fit=8*(size+1);
    for(i=0;i<GFX_CODE_LENGTHS;i++)if(often[i]){
        fit+=often[i]*next.len[i];
        if(old!=~0u)old=len[i]?old+often[i]*len[i]:~0u;
    }
    k->at=0;
    if(fit<old){
        gfx_code_numbers(&next);
        c->now=next;c->set=1;
        gfx_pack_room(k,size+1);
        out[k->n++]=GFX_OP_TABLE;
        memcpy(out+k->n,table,size);k->n+=size;
    }
    c->bit=0;
    for(i=0;i<n;i++){
        const gfx_token *q=c->token+i;
        unsigned s=q->what==GFX_TOKEN_PIXEL?q->pixel:gfx_code_symbol(q->what,q->many),need=len[s],r=0,x=0,a=0,b=0,cl=(s-256)%32;
        if(q->what!=GFX_TOKEN_PIXEL)need+=gfx_code_more(cl);
        if(q->what==GFX_CODE_MATCH){
            gfx_code_back(q->back,&r,&x);
            a=gfx_code_class(r);b=gfx_code_class(x);
            need+=len[GFX_CODE_SYMBOLS+a]+len[GFX_CODE_SYMBOLS+GFX_CODE_BACK+b]+gfx_code_more(a)+gfx_code_more(b);
        }
        if(c->bit&&8*(k->n%GFX_CHUNK_BYTES)+c->bit+need+len[GFX_CODE_END]>8*GFX_CHUNK_BYTES)gfx_code_end(c,1);
        if(!c->bit){
            gfx_pack_room(k,20);
            memset(out+k->n,0,GFX_CHUNK_BYTES-k->n%GFX_CHUNK_BYTES);
            out[k->n]=GFX_OP_CODED;c->bit=8;
        }
        gfx_code_bits(c,c->now.code[s],len[s]);
        if(q->what!=GFX_TOKEN_PIXEL)gfx_code_bits(c,q->many-gfx_code_least(q->what)-gfx_code_first(cl),gfx_code_more(cl));
        if(q->what==GFX_CODE_MATCH){
            s=GFX_CODE_SYMBOLS+a;
            gfx_code_bits(c,c->now.code[s],len[s]);gfx_code_bits(c,r-gfx_code_first(a),gfx_code_more(a));
            s=GFX_CODE_SYMBOLS+GFX_CODE_BACK+b;
            gfx_code_bits(c,c->now.code[s],len[s]);gfx_code_bits(c,x-gfx_code_first(b),gfx_code_more(b));
        }
        k->at+=q->many;
    }
    gfx_code_end(c,0);
    memcpy(k->shown,px,end);
    return k->n;
}
#endif

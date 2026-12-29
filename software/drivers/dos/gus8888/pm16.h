/* SPDX-License-Identifier: MIT */
/* pm16.h - for the tests: on as a 16-bit protected-mode program (pm16.asm) */
#ifndef PM16_H
#define PM16_H
#include <i86.h>
#include <stdio.h>
#include <dos.h>

extern int pm16_enter(void);            /* 0 = done.  Segments are selectors from here on */
extern int pm16_popf(void);             /* 1 = a POPF gives the interrupts back */
extern void pm16_isr(void);             /* a handler that calls this: */
void (*pm16_body)(void);
extern unsigned pm16_cs(void);
#pragma aux pm16_cs = "mov ax,cs" value [ax];

/* memory below 1 MB for the DMA chip: its selector, 0 = none; *seg = where it is */
static unsigned pm16_dosmem(unsigned paras, unsigned *seg)
{
  union REGS r;
  r.w.ax = 0x100;
  r.w.bx = paras;
  int86(0x31, &r, &r);
  *seg = r.w.ax;
  return r.w.cflag ? 0 : r.w.dx;
}
static void __far *pm16_getvect(unsigned v)
{
  union REGS r;
  r.w.ax = 0x204;
  r.w.bx = v;
  int86(0x31, &r, &r);
  return MK_FP(r.w.cx, r.w.dx);
}
/* p = 0: pm16_isr.  (The compiler makes far addresses of functions with a real-mode segment.) */
static void pm16_setvect(unsigned v, void __far *p)
{
  union REGS r;
  r.w.ax = 0x205;
  r.w.bx = v;
  r.w.cx = p ? FP_SEG(p) : pm16_cs();
  r.w.dx = p ? FP_OFF(p) : (unsigned)pm16_isr;
  int86(0x31, &r, &r);
}
/* the C library's exit loads real-mode segments */
static void pm16_exit(unsigned char code)
{
  union REGS r;
  fflush(stdout);
  r.h.ah = 0x4C;
  r.h.al = code;
  int86(0x21, &r, &r);
}
#endif

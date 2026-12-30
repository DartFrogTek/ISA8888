#include "dos_it8888.h"

/* it8dos -sim (dos_sim.c): every access goes to the simulated machine. */

u8 it8_in8(u16 port) {
  if (it8_sim)
    return sim_in8(port);

#if defined(__WATCOMC__)
  return inp(port);
#else
  return 0xFF;
#endif
}

u16 it8_in16(u16 port) {
  if (it8_sim)
    return sim_in16(port);

#if defined(__WATCOMC__)
  return inpw(port);
#else
  (void)port;
  return 0xFFFFu;
#endif
}

u32 it8_in32(u16 port) {
  if (it8_sim)
    return sim_in32(port);

#if defined(__WATCOMC__)
  {
  u32 v = 0;
  /* PCI config mechanism #1 needs 32-bit I/O through CF8/CFC.
     The build script uses -3, and .386 makes the inline assembler accept EAX
     even if an older/hand-run command accidentally defaults to 8086 mode. */
  __asm {
        .386
        mov dx, port
        in  eax, dx
        mov dword ptr v, eax
  }
  return v;
  }
#else
  (void)port;
  return 0xFFFFFFFFul;
#endif
}

void it8_out8(u16 port, u8 v) {
  if (it8_sim) {
    sim_out8(port, v);
    return;
  }

#if defined(__WATCOMC__)
  outp(port, v);
#else
  (void)port;
  (void)v;
#endif
}

void it8_out16(u16 port, u16 v) {
  if (it8_sim) {
    sim_out16(port, v);
    return;
  }

#if defined(__WATCOMC__)
  outpw(port, v);
#else
  (void)port;
  (void)v;
#endif
}

void it8_out32(u16 port, u32 v) {
  if (it8_sim) {
    sim_out32(port, v);
    return;
  }

#if defined(__WATCOMC__)
  __asm {
        .386
        mov dx, port
        mov eax, dword ptr v
        out dx, eax
  }
#else
  (void)port;
  (void)v;
#endif
}

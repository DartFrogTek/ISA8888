/* SPDX-License-Identifier: MIT */
/*
 * it8trans.h - code of a resident driver that does not stay in memory.
 *
 * The linker puts the class TRANS behind the stack ("order clname CODE ... clname
 * STACK clname TRANS", build_watcom.bat), so _dos_keep can end before it.  The C
 * start-up code gives back what is behind the stack, and DOS writes its mark for
 * the free memory there: that hits trans_pad.  main() then takes the memory back
 * with trans_keep().  Nothing may be allocated before: so main() has no arguments
 * and nobody calls getenv(), whose start-up code would.  trans_args() and
 * trans_env() are here for that.
 *
 * Include it as the first thing in the segment TRANS_TEXT.
 */
#ifndef IT8TRANS_H
#define IT8TRANS_H
extern void trans_nops(void);
#pragma aux trans_nops = "nop" "nop" "nop" "nop" "nop" "nop" "nop" "nop";
void trans_pad(void) { trans_nops(); trans_nops(); trans_nops(); trans_nops(); trans_nops(); trans_nops(); }

extern unsigned __near _STACKLOW;     /* C start-up code: the lowest byte of its stack */

/* `code`: the segment of TRANS_TEXT, which is less than 64 KB */
static void trans_keep(unsigned code) {
  unsigned most;
  if (_dos_setblock(code - _psp + 0x1000u, _psp, &most) != 0)
    _dos_setblock(most, _psp, &most);
}

/* The command line in words, for main() without arguments.  argv[0] is empty. */
#define TRANS_WORDS 12
static char *trans_argv[TRANS_WORDS + 1];
static int trans_args(void) {
  static char b[128];
  unsigned char __far *t = (unsigned char __far *)MK_FP(_psp, 0x80);
  int n = 1, i, len = t[0] < 127 ? t[0] : 126;
  trans_argv[0] = b + 127;
  for (i = 0; i < len; ++i)
    b[i] = (char)(t[1 + i] <= ' ' ? 0 : t[1 + i]);
  for (i = 0; i < len && n < TRANS_WORDS; ++i)
    if (b[i] && (!i || !b[i - 1]))
      trans_argv[n++] = b + i;
  return n;
}

#ifndef TRANS_NO_ENV
/* The value of a DOS variable, or NULL. */
static const char __far *trans_env(const char *name) {
  unsigned seg = *(unsigned __far *)MK_FP(_psp, 0x2C), n = strlen(name);
  const char __far *e = (const char __far *)MK_FP(seg, 0);
  if (!seg)
    return NULL;
  for (; *e; e += _fstrlen(e) + 1u)
    if (!_fmemicmp(e, name, n) && e[n] == '=')
      return e + n + 1u;
  return NULL;
}
#endif
#endif

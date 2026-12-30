/* SPDX-License-Identifier: MIT */
/*
 * isa8888_crt.h - C library calls that Microsoft's compiler wants in another
 * form (warning C4996), for the simulated cards, the tests and it8888ctl.
 * Elsewhere they are the plain ones.
 *
 *   isa8888_fopen(path, mode)   opened for sharing, as fopen does, so that a
 *                               log can be read while it is written
 *   isa8888_getenv(name)        NULL if it is not set.  With Microsoft's
 *                               compiler the text is good for the next 15 calls
 *                               of the same thread and has at most 1023 characters
 *   isa8888_sscanf, _fscanf     numbers only: %s and %c need a size there
 */
#ifndef ISA8888_CRT_H
#define ISA8888_CRT_H
#include <stdio.h>
#include <stdlib.h>
#ifdef _MSC_VER
#include <share.h>
#define isa8888_fopen(path, mode) _fsopen((path), (mode), _SH_DENYNO)
#define isa8888_sscanf sscanf_s
#define isa8888_fscanf fscanf_s
static __inline const char *isa8888_getenv(const char *name)
{
  static __declspec(thread) char text[16][1024];
  static __declspec(thread) unsigned next;
  char *t = text[next++ & 15u];
  size_t n = 0;
  return getenv_s(&n, t, sizeof(text[0]), name) == 0 && n ? t : NULL;
}
#else
#define isa8888_fopen fopen
#define isa8888_sscanf sscanf
#define isa8888_fscanf fscanf
#define isa8888_getenv getenv
#endif
#endif

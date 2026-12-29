/* SPDX-License-Identifier: MIT */
/* An Ortec ISA card that the user has named: see isa8888_ortec.h. */
#include "isa8888_ortec.h"

uint32_t isa8888_ortec_mem(const char *s)
{
  uint32_t m;
  if (*s == 'c' || *s == 'C') m = 0xC0000ul;
  else if (*s == 'd' || *s == 'D') m = 0xD0000ul;
  else return 0;
  if (s[1] != '0' || s[2] != '0' || s[3] != '0') return 0;
  s += 4;
  if (*s == '0') ++s;
  if (*s == 'h' || *s == 'H') ++s;
  return *s ? 0 : m;
}

int isa8888_ortec_declare(isa8888_found *f, uint32_t mem)
{
  int i;
  if (mem != 0xC0000ul && mem != 0xD0000ul) return ISA8888_ORTEC_BAD_MEM;
  f->ortec = mem;
  if (f->pgfx || f->picomem) return ISA8888_ORTEC_PORTS_TAKEN;
  for (i = 0; i < f->n_areas; ++i)
    if (f->area[i].kind == ISA8888_MEM_ROM && f->area[i].first < mem + ISA8888_ORTEC_MEM_BYTES && f->area[i].last >= mem)
      return ISA8888_ORTEC_MEM_TAKEN;
  return ISA8888_ORTEC_OK;
}

int isa8888_ortec_pnp_clash(const isa8888_pnp *p)
{
  int i, k;
  for (i = 0; i < p->n_parts; ++i)
    for (k = 0; k < p->part[i].n_io; ++k)
      if (p->part[i].state == ISA8888_PNP_ON && p->part[i].io[k] >= 0x280u && p->part[i].io[k] <= ISA8888_ORTEC_PORT_LAST) return i;
  return -1;
}

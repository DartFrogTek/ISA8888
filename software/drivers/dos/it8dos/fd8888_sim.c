/*
 * fd8888 with a simulated card (FD_SIM, included by fd8888.c): dos_sim.c's
 * machine behind the port I/O, and a disk image, kept in extended memory, as
 * the disk.  To be run in an emulator that starts a real DOS.
 *
 *   fd8888s in:disk.img            load it with this disk (360K or 1.2 MB)
 *   fd8888s stall in:disk.img      the same, and one access after 300 sectors takes 50 ms
 *   fd8888s disk:none|on|wp        later: take the disk out, put it in, protect it
 *   fd8888s swap:other.img         later: another disk
 *   fd8888s out:disk.img           later: what is on the disk now
 *
 * Extended memory at 2 MB is used without asking anyone: no HIMEM.SYS.
 */
#include <fcntl.h>

#define SIM_XMEM 0x200000ul

static void xcopy(u32 to, u32 from, unsigned bytes) {
  static u8 gdt[48];
  union REGS q;
  struct SREGS s;
  memset(gdt, 0, sizeof gdt);
#define DESC(i, a) (gdt[i] = 0xFF, gdt[i + 1] = 0xFF, gdt[i + 2] = (u8)(a), gdt[i + 3] = (u8)((a) >> 8), \
                    gdt[i + 4] = (u8)((a) >> 16), gdt[i + 5] = 0x93, gdt[i + 7] = (u8)((a) >> 24))
  DESC(16, from);
  DESC(24, to);
  q.h.ah = 0x87;
  q.x.cx = bytes / 2u;
  q.x.si = FP_OFF(gdt);
  s.es = s.ds = FP_SEG(gdt);
  int86x(0x15, &q, &q, &s);
}
static u32 lin(const void IT8_FAR *p) { return ((u32)FP_SEG(p) << 4) + FP_OFF(p); }

static void img_io(int wr, u32 lba, u8 IT8_FAR *sec) {
  u32 x = SIM_XMEM + lba * 512ul;
  if (wr) xcopy(x, lin(sec), 512);
  else xcopy(lin(sec), x, 512);
}

/* sectors a track, 0 = failed */
static unsigned img_load(const char *name) {
  static u8 b[8192];
  int h;
  unsigned n;
  u32 at = 0;
  if (_dos_open(name, O_RDONLY, &h) != 0)
    return 0;
  while (_dos_read(h, b, sizeof b, &n) == 0 && n) {
    xcopy(SIM_XMEM + at, lin(b), n);
    at += n;
  }
  _dos_close(h);
  return at == 368640ul ? 9u : at == 1228800ul ? 15u : 0;
}

static int img_save(const char *name) {
  static u8 b[8192];
  int h;
  unsigned n;
  u32 at, len;
  union REGS o;
  struct SREGS s;
  (void)resident(4, &o, &s);
  len = o.x.cx == 15u ? 1228800ul : 368640ul;
  if (_dos_creat(name, 0, &h) != 0)
    return 1;
  for (at = 0; at < len; at += sizeof b) {
    xcopy(lin(b), SIM_XMEM + at, sizeof b);
    if (_dos_write(h, b, sizeof b, &n) != 0 || n != sizeof b)
      return 1;
  }
  _dos_close(h);
  say_n("simulated card: faults ", o.x.dx, 10);
  if (o.x.dx) {
    say("  ");
    say((const char *)MK_FP(s.es, o.x.bx));
  }
  say("\r\n");
  return 0;
}

static int disk_state(unsigned state, unsigned spt) {
  union REGS q;
  q.x.ax = (FD_CALL << 8) | 3u;
  q.x.dx = 0;
  q.x.cx = (spt << 8) | state;
  int86(0x13, &q, &q);
  return 0;
}

static const char *sim_mode = "-sim:asm";

/* 1 = go on loading; 0 and *i < 0 = done, exit code -*i - 1 */
static int fd_sim_arg(const char *a, int *i) {
  unsigned n;
  if (!strcmp(a, "stall")) {
    sim_mode = "-sim:stall";
    return 1;
  }
  if (!strncmp(a, "in:", 3) && (n = img_load(a + 3)) != 0) {
    sim_disk_spt = n;
    return 1;
  }
  if (!strncmp(a, "swap:", 5) && (n = img_load(a + 5)) != 0)
    *i = -1 - disk_state(1, n);
  else if (!strncmp(a, "out:", 4))
    *i = -1 - img_save(a + 4);
  else if (!strncmp(a, "disk:", 5))
    *i = -1 - disk_state(a[5] == 'n' ? 0 : a[5] == 'w' ? 2 : 1, 0);
  return 0;
}

static int s_wr(void *c, uint8_t off, uint32_t v) {
  (void)c;
  it8_pci_write(bus, dev, fn, off, 4, isa8888_path_slow_decode(off, 4, v, NULL));
  return 0;
}
static int s_init(void *c) {
  static IT8_CONTEXT x;
  (void)c;
  it8_zero_context(&x);
  x.pci.bus = bus;
  x.pci.dev = dev;
  x.pci.fn = fn;
  return it8_apply_default_init(&x) == IT8_OK ? 0 : 1;
}
static int s_bridges(void *c) {
  static const u8 at[2][3] = { { 0, 0x1C, 3 }, { 3, 0, 0 } };
  int i;
  (void)c;
  for (i = 0; i < 2; ++i) {
    it8_bridge_set_iowin(at[i][0], at[i][1], at[i][2], it8_alias, (u32)it8_alias + 0xFFFul);
    it8_pci_write(at[i][0], at[i][1], at[i][2], 0x04, 2, 7);
    it8_pci_write(at[i][0], at[i][1], at[i][2], 0x3E, 2, 0);
  }
  return 0;
}

static int fd_sim_setup(void) {
  isa8888_setup_ops op;
  isa8888_setup_report rep;
  if (!it8_sim_start(sim_mode))
    return 0;
  sim_disk_io = img_io;
  if (!find_it8888())
    return 0;
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  op.cfg_write = s_wr;
  op.init = s_init;
  op.bridges = s_bridges;
  return isa8888_setup_run(&op, it8_alias, &rep) == ISA8888_SETUP_OK;
}

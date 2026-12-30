#include "dos_svc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void) {
  puts("it8dos - IT8888 DOS bring-up utility");
  puts("usage:");
  puts("  it8dos test [sha=..] [out=..]        ; card setup, then test every card that answers (README_DOS.md)");
  puts("  it8dos cards                         ; card setup, then the list of cards that answer");
  puts("  it8dos setup                         ; the card setup alone: once per boot, for every card type");
  puts("  it8dos setup disks                   ; the same with a SCSI card's port open too, for hd8888 and id8888 in one boot");
  puts("  it8dos reboot                        ; restarts the PC");
  puts("  it8dos mode adlib                    ; PicoGUS to another mode: gus, sb, adlib, midi, psg, usb");
  puts("  it8dos dma                           ; after jemmex: keeps memory below 16 MB for gus8888");
  puts("  it8dos info");
  puts("  it8dos init");
  puts("  it8dos dumpcfg");
  puts("  it8dos bridge <bus> <dev> <fn> <basehex> <limithex>   ; e.g. 00 1c "
       "00 8000 8fff");
  puts("  it8dos in <porthex> [1|2|4]");
  puts("  it8dos out <porthex> <valuehex> [1|2|4]");
  puts("  it8dos ddmaprobe <ch>");
  puts("  it8dos ddmafill <size> <valuehex>");
  puts("  it8dos ddmaarm <ch> <dir> <count> [flagshex]           ; dir 1 "
       "ISA->RAM, 2 RAM->ISA");
  puts("  it8dos ddmastart <ch> <dir> <count> [flagshex]");
  puts("  it8dos path                          ; PCI path and GUS set-up, no writes");
  puts("  it8dos gussetup                      ; once per boot: init, bridge windows, GUS decode");
  puts("  it8dos gusup [bytes] [dram_addr]     ; one GUS DDMA upload + read-back (8192 at 100h)");
  puts("  it8dos clock                         ; check the microsecond clock");
  puts("  it8dos -sim[:mode] <command>         ; run on a simulated machine, no real port");
  puts("                                         modes: ok notc nocard gone slow asm stall two bus");
  puts("  it8dos -a <aliashex> <command>       ; alias block other than 8000 (also: set IT8ALIAS=A000)");
  puts("  it8dos -c 2 <command>                ; the second ISA8888 of this PC, ports 9000-9FFF");
  puts("  it8dos -c 2 setup scsi               ; ... with a SCSI card on it, for hd8888");
  puts("  it8dos <command> + <command> ...     ; several commands in one run, stop at a failure");
  puts("                                         (\"card 2\" in between: the rest is for the second ISA8888)");
  puts("notes:");
  puts("  DOS buffer is conventional memory; physical address is "
       "segment*16+offset.");
  puts("  Default DDMA init writes cfg40/44/48/4c/50/54 from the working Win10 "
       "path.");
}

static u32 hx(const char *s) { return strtoul(s, NULL, 16); }
static u32 num(const char *s) { return strtoul(s, NULL, 0); }

static int find_ctx(IT8_CONTEXT *ctx) {
  it8_zero_context(ctx);
  if (!it8_find_card(&ctx->pci))
    return 0;
  it8_refresh_ddma_bases(ctx);
  return 1;
}

static void print_info(IT8_CONTEXT *ctx) {
  int i;
  u32 cmd = it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, 0x04, 4);
  printf("IT8888 at %02X:%02X.%u rev %02X cmd/status=%08lX\n", ctx->pci.bus,
         ctx->pci.dev, ctx->pci.fn, ctx->pci.revision, cmd);
  printf(
      "cfg40=%08lX cfg44=%08lX cfg48=%08lX cfg4c=%08lX cfg50=%08lX "
      "cfg54=%08lX\n",
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_CH01, 4),
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_CH23, 4),
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_CH45, 4),
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_CH67, 4),
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_50, 4),
      it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, IT8888_CFG_54, 4));
  for (i = 0; i < 8; ++i)
    printf("ch%d ddma base=%04X%s\n", i, ctx->DdmaBase[i],
           i == 4 ? " cascade/reserved" : "");
}

static int run(int argc, char **argv);

static u16 first_alias = 0x8000u;      /* the first ISA8888's port block: IT8ALIAS is that one's */
static void card_alias(void) {
  it8_alias = it8_card > 1u ? (u16)(0x8000u + (it8_card - 1u) * 0x1000u) : first_alias;
}
static int pick_card(const char *n) {
  unsigned k = (unsigned)strtoul(n, NULL, 10);
  if (k < 1u || k > 8u) {
    printf("card %s: must be 1 for the first ISA8888, 2 for the second, and so on\n", n);
    return 0;
  }
  it8_card = k;
  return 1;
}

/* "a + b": run a, then b in the same process (for -sim, whose simulated
   machine lives only as long as one it8dos run), stopping at the first
   command that fails. */
int main(int argc, char **argv) {
  int s, e, rc = 0, given = 0;
  if (argc < 2) {
    usage();
    return 1;
  }

  {
    const char *env = getenv("IT8ALIAS");
    if (env && *env) it8_alias = first_alias = (u16)strtoul(env, NULL, 16);
  }
  while (argc >= 3 && (!strcmp(argv[1], "-a") || !strcmp(argv[1], "-c"))) {
    if (argv[1][1] == 'a') {
      it8_alias = (u16)strtoul(argv[2], NULL, 16);
      given = 1;
    } else {
      if (!pick_card(argv[2]))
        return 1;
    }
    argv += 2;
    argc -= 2;
  }
  if (!given)
    card_alias();
  first_alias = it8_card > 1u && given ? 0x8000u : it8_alias;
  if ((it8_alias & 0x0FFFu) != 0 || it8_alias < 0x1000u) {
    printf("alias %04X: must be a 4 KB block from 1000 to F000\n", it8_alias);
    return 1;
  }
  if (argc < 2) {
    usage();
    return 1;
  }
  if (!strncmp(argv[1], "-sim", 4)) {
    if (!it8_sim_start(argv[1]))
      return 1;
    argv++;
    argc--;
    if (argc < 2) {
      usage();
      return 1;
    }
  }
  for (s = 1; s < argc && rc == 0; s = e + 1) {
    for (e = s; e < argc && strcmp(argv[e], "+"); ++e)
      ;
    if (e == s) {
      usage();
      return 1;
    }
    argv[e] = NULL;
    if (s > 1)
      printf("--- %s\n", argv[s]);
    rc = run(e - s + 1, argv + s - 1);
  }
  return rc;
}

static int run(int argc, char **argv) {
  IT8_CONTEXT ctx;
  if (!strcmp(argv[1], "card") && argc >= 3) {   /* the commands after it are for that ISA8888 */
    if (!pick_card(argv[2]))
      return 1;
    card_alias();
    return 0;
  }
  if (!strcmp(argv[1], "setup") || !strcmp(argv[1], "cards") || !strcmp(argv[1], "test"))
    return it8_cmd_cards(argc, argv);
  if (!strcmp(argv[1], "mode"))
    return it8_cmd_mode(argc, argv);
  if (!strcmp(argv[1], "reboot"))
    return it8_cmd_reboot();
  if (!strcmp(argv[1], "path"))
    return it8_cmd_path();
  if (!strcmp(argv[1], "gussetup"))
    return it8_cmd_gussetup();
  if (!strcmp(argv[1], "gusup"))
    return it8_cmd_gusup(argc, argv);
  if (!strcmp(argv[1], "clock"))
    return it8_cmd_clock();
  if (!strcmp(argv[1], "dma"))
    return it8_cmd_dma();

  if (!strcmp(argv[1], "bridge")) {
    if (argc < 7) {
      usage();
      return 1;
    }
    if (it8_bridge_set_iowin((u8)hx(argv[2]), (u8)hx(argv[3]), (u8)hx(argv[4]),
                             hx(argv[5]), hx(argv[6])) != IT8_OK) {
      puts("bridge window failed");
      return 2;
    }
    puts("bridge I/O window programmed");
    return 0;
  }

  if (!find_ctx(&ctx))
    return 2;
  vdma8237_reset(&ctx);

  if (!strcmp(argv[1], "info")) {
    print_info(&ctx);
  } else if (!strcmp(argv[1], "init")) {
    if (it8_apply_default_init(&ctx) != IT8_OK) {
      puts("init failed");
      return 2;
    }
    print_info(&ctx);
  } else if (!strcmp(argv[1], "dumpcfg")) {
    it8_dump_cfg(&ctx.pci);
  } else if (!strcmp(argv[1], "in")) {
    u16 p;
    u8 w;
    if (argc < 3) {
      usage();
      return 1;
    }
    p = (u16)hx(argv[2]);
    w = (argc >= 4) ? (u8)num(argv[3]) : 1;
    if (w == 1)
      printf("%02X\n", it8_in8(p));
    else if (w == 2)
      printf("%04X\n", it8_in16(p));
    else if (w == 4)
      printf("%08lX\n", it8_in32(p));
    else {
      puts("bad width");
      return 1;
    }
  } else if (!strcmp(argv[1], "out")) {
    u16 p;
    u32 v;
    u8 w;
    if (argc < 4) {
      usage();
      return 1;
    }
    p = (u16)hx(argv[2]);
    v = hx(argv[3]);
    w = (argc >= 5) ? (u8)num(argv[4]) : 1;
    if (w == 1)
      it8_out8(p, (u8)v);
    else if (w == 2)
      it8_out16(p, (u16)v);
    else if (w == 4)
      it8_out32(p, v);
    else {
      puts("bad width");
      return 1;
    }
  } else if (!strcmp(argv[1], "ddmaprobe")) {
    u8 ch, i, v;
    u16 port;
    if (argc < 3) {
      usage();
      return 1;
    }
    it8_apply_default_init(&ctx);
    ch = (u8)num(argv[2]);
    for (i = 0; i < 16; ++i) {
      if (it8_ddma_r8(&ctx, ch, i, &v, &port) != IT8_OK) {
        puts("probe failed");
        return 2;
      }
      printf("%04X+%X = %02X\n", ctx.DdmaBase[ch], i, v);
    }
  } else if (!strcmp(argv[1], "ddmafill")) {
    u32 size;
    u8 val;
    if (argc < 4) {
      usage();
      return 1;
    }
    size = num(argv[2]);
    val = (u8)hx(argv[3]);
    if (it8_dma_alloc(&ctx, size) != IT8_OK) {
      puts("dma alloc failed");
      return 2;
    }
    it8_dma_fill(&ctx, 0, size, val);
    printf("DMA buffer phys=%08lX size=%lu filled=%02X\n", ctx.dma.phys,
           ctx.dma.size, val);
    it8_dma_dump(&ctx, 0, size > 128 ? 128 : size);
    it8_dma_free(&ctx);
  } else if (!strcmp(argv[1], "ddmaarm") || !strcmp(argv[1], "ddmastart")) {
    IT8_DDMA_REQUEST r;
    IT8_DDMA_STATUS st;
    u32 size;
    if (argc < 5) {
      usage();
      return 1;
    }
    memset(&r, 0, sizeof(r));
    r.Channel = (u8)num(argv[2]);
    r.Direction = (u8)num(argv[3]);
    r.Count = num(argv[4]);
    r.Flags = (argc >= 6)
                  ? hx(argv[5])
                  : (IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK);
    r.BufferOffset = 0;
    size = r.Count;
    if (it8_dma_alloc(&ctx, size) != IT8_OK) {
      puts("dma alloc failed");
      return 2;
    }
    it8_dma_fill(&ctx, 0, size, 0x00);
    if (it8_ddma_arm(&ctx, &r, &st) != IT8_OK) {
      puts("ddma arm failed");
      it8_dma_free(&ctx);
      return 2;
    }
    it8_print_ddma_status(&st);
    if (!strcmp(argv[1], "ddmastart")) {
      if (it8_ddma_start(&ctx, &st) != IT8_OK) {
        puts("ddma start failed");
        it8_dma_free(&ctx);
        return 2;
      }
      it8_print_ddma_status(&st);
      it8_ddma_poll(&ctx, &st);
      it8_print_ddma_status(&st);
    }
    puts("Leaving DOS buffer allocated only for command lifetime; for real "
         "device transfer, program card before exit.");
    it8_dma_free(&ctx);
  } else {
    usage();
    return 1;
  }
  return 0;
}

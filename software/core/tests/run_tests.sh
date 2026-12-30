#!/usr/bin/env bash
# Build and run the core tests with the host C compiler (gcc or clang).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
core="$here/.."
out="${OUT:-$here/build}"
mkdir -p "$out"
cflags="-std=c99 -O1 -g -Wall -Wextra"
${CC:-cc} $cflags -I"$core/cards" \
  "$here/test_bridge.c" "$core/cards/isa8888_bridge.c" -o "$out/test_bridge"
${CC:-cc} $cflags -D_DEFAULT_SOURCE -I"$core/cards" \
  "$here/test_sb_lend.c" "$core/cards/isa8888_bridge.c" -o "$out/test_sb_lend"
${CC:-cc} $cflags \
  "$here/test_vdma8237.c" "$core/hw/vdma8237.c" -o "$out/test_vdma8237"
${CC:-cc} $cflags \
  "$here/test_fdc.c" "$core/fdc/fdc.c" -o "$out/test_fdc"
${CC:-cc} $cflags \
  "$here/test_floppy.c" "$core/cards/isa8888_floppy.c" "$core/backends/sim/isa8888_fdc_sim.c" \
  "$core/fdc/fdc.c" -o "$out/test_floppy"
${CC:-cc} $cflags \
  "$here/test_fdcgus.c" "$core/cards/isa8888_fdcgus.c" "$core/cards/isa8888_floppy.c" "$core/cards/isa8888_gf1.c" \
  "$core/backends/sim/isa8888_fdc_sim.c" "$core/fdc/fdc.c" -o "$out/test_fdcgus"
${CC:-cc} $cflags \
  "$here/test_share.c" "$core/cards/isa8888_share.c" "$core/cards/isa8888_bridge.c" "$core/cards/isa8888_floppy.c" \
  "$core/backends/sim/isa8888_fdc_sim.c" "$core/fdc/fdc.c" -lpthread -o "$out/test_share"
${CC:-cc} $cflags -D_DEFAULT_SOURCE -I"$core/cards" \
  "$here/test_pair.c" "$core/cards/isa8888_pair.c" "$core/cards/isa8888_bridge.c" "$core/backends/sim/isa8888_pair_sim.c" \
  "$core/backends/sim/isa8888_backend_sim.c" "$core/backends/sim/isa8888_fdc_sim.c" "$core/fdc/fdc.c" -o "$out/test_pair"
${CC:-cc} $cflags \
  "$here/test_ddma.c" "$core/hw/ddma.c" -o "$out/test_ddma"
${CC:-cc} $cflags \
  "$here/test_safety.c" "$core/hw/safety.c" -o "$out/test_safety"
${CC:-cc} $cflags \
  "$here/test_it8888_cfg.c" "$core/hw/it8888_cfg.c" -o "$out/test_it8888_cfg"
${CC:-cc} $cflags \
  "$here/test_pci_path.c" "$core/hw/pci_path.c" -o "$out/test_pci_path"
${CC:-cc} $cflags \
  "$here/test_aspm_auto.c" "$core/hw/aspm_auto.c" -o "$out/test_aspm_auto"
${CC:-cc} $cflags \
  "$here/test_gf1.c" "$core/cards/isa8888_gf1.c" -o "$out/test_gf1"
${CC:-cc} $cflags \
  "$here/test_service_hw.c" "$core/hw/service_hw.c" "$core/hw/ddma.c" "$core/hw/it8888_cfg.c" \
  -o "$out/test_service_hw"
${CC:-cc} $cflags -I"$core/cards" \
  "$here/test_card_select.c" -o "$out/test_card_select"
${CC:-cc} $cflags \
  "$here/test_mem.c" "$core/cards/isa8888_mem.c" "$core/hw/it8888_cfg.c" "$core/hw/pci_path.c" -o "$out/test_mem"
${CC:-cc} $cflags \
  "$here/test_ne2k.c" "$core/cards/isa8888_ne2k.c" -o "$out/test_ne2k"
${CC:-cc} $cflags \
  "$here/test_nic.c" "$core/cards/isa8888_nic.c" -o "$out/test_nic"
${CC:-cc} $cflags \
  "$here/test_setup.c" "$core/hw/setup.c" "$core/hw/it8888_cfg.c" -o "$out/test_setup"
${CC:-cc} $cflags \
  "$here/test_find.c" "$core/cards/isa8888_find.c" "$core/cards/isa8888_mem.c" "$core/cards/isa8888_gf1.c" "$core/hw/setup.c" \
  "$core/hw/it8888_cfg.c" -o "$out/test_find"
${CC:-cc} $cflags \
  "$here/test_pnp.c" "$core/cards/isa8888_pnp.c" "$core/cards/isa8888_find.c" "$core/cards/isa8888_mem.c" "$core/cards/isa8888_gf1.c" \
  "$core/hw/setup.c" "$core/hw/it8888_cfg.c" -o "$out/test_pnp"
${CC:-cc} $cflags \
  "$here/test_ortec.c" "$core/cards/isa8888_ortec.c" "$core/cards/isa8888_pnp.c" "$core/cards/isa8888_find.c" "$core/cards/isa8888_mem.c" \
  "$core/cards/isa8888_gf1.c" "$core/hw/setup.c" "$core/hw/it8888_cfg.c" -o "$out/test_ortec"
${CC:-cc} $cflags \
  "$here/test_scsi.c" "$core/cards/isa8888_scsi.c" -o "$out/test_scsi"
${CC:-cc} $cflags \
  "$here/test_scsi_disk.c" "$core/cards/isa8888_scsi_disk.c" "$core/cards/isa8888_scsi.c" -o "$out/test_scsi_disk"
${CC:-cc} $cflags \
  "$here/test_ide.c" "$core/cards/isa8888_ide.c" -o "$out/test_ide"
${CC:-cc} $cflags \
  "$here/test_ide_disk.c" "$core/cards/isa8888_ide_disk.c" "$core/cards/isa8888_ide.c" -o "$out/test_ide_disk"
${CC:-cc} $cflags \
  "$here/test_multi.c" "$core/cards/isa8888_multi.c" -o "$out/test_multi"
${CC:-cc} $cflags \
  "$here/test_pgus.c" "$core/cards/isa8888_pgus.c" "$core/cards/isa8888_mke.c" "$core/cards/isa8888_gf1.c" -o "$out/test_pgus"
${CC:-cc} $cflags -I"$core/cards" \
  "$here/test_ports.c" "$core/cards/isa8888_bridge.c" -o "$out/test_ports"
${CC:-cc} $cflags \
  "$here/test_irq_route.c" "$core/hw/irq_route.c" -o "$out/test_irq_route"
${CC:-cc} $cflags \
  "$here/test_irqline.c" -o "$out/test_irqline"
${CC:-cc} $cflags \
  "$here/test_irqwire.c" -o "$out/test_irqwire"
${CC:-cc} $cflags \
  "$here/test_recover.c" "$core/hw/recover.c" -o "$out/test_recover"
${CC:-cc} $cflags -D_DEFAULT_SOURCE -I"$core/cards" \
  "$here/test_dosfront_d16.c" "$core/cards/isa8888_dosfront.c" "$core/cards/isa8888_bridge.c" "$core/hw/vdma8237.c" \
  -o "$out/test_dosfront_d16"
${CC:-cc} $cflags \
  "$here/test_dosfront.c" "$core/cards/isa8888_dosfront.c" "$core/cards/isa8888_bridge.c" "$core/hw/vdma8237.c" \
  -o "$out/test_dosfront"
${CC:-cc} $cflags -D_DEFAULT_SOURCE -I"$core/cards" \
  "$here/test_dosfront_pair.c" "$core/cards/isa8888_dosfront.c" "$core/cards/isa8888_pair.c" "$core/cards/isa8888_bridge.c" \
  "$core/hw/vdma8237.c" "$core/backends/sim/isa8888_pair_sim.c" "$core/backends/sim/isa8888_backend_sim.c" \
  "$core/backends/sim/isa8888_fdc_sim.c" "$core/fdc/fdc.c" -o "$out/test_dosfront_pair"
"$out/test_bridge"
"$out/test_sb_lend"
"$out/test_vdma8237"
"$out/test_fdc"
"$out/test_floppy"
"$out/test_fdcgus"
"$out/test_share"
"$out/test_pair"
"$out/test_ddma"
"$out/test_safety"
"$out/test_it8888_cfg"
"$out/test_pci_path"
"$out/test_aspm_auto"
"$out/test_gf1"
"$out/test_service_hw"
"$out/test_card_select"
"$out/test_mem"
"$out/test_ne2k"
"$out/test_nic"
"$out/test_setup"
"$out/test_find"
"$out/test_pnp"
"$out/test_ortec"
"$out/test_scsi"
"$out/test_scsi_disk"
"$out/test_ide"
"$out/test_ide_disk"
"$out/test_multi"
"$out/test_pgus"
"$out/test_ports"
"$out/test_recover"
"$out/test_irq_route"
"$out/test_irqline"
"$out/test_irqwire"
"$out/test_dosfront"
"$out/test_dosfront_d16"
"$out/test_dosfront_pair"

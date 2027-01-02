# card_captures.psd1: what card_capture.ps1 does with each card (2027-01-01).
#
# Each operation runs a test that exists already; only the trigger on the TLA differs.
#   Id       its name, and its folder in the run
#   Trigger  the saved TLA system, triggers\<name>.tla next to tla_helper.vbs on the TLA (docs\isa8888\card-captures.md)
#   Run      what it runs: arguments of it8888ctl, or <script>.ps1 and its arguments from the driver's tests folder
#   Pass     what its output must have, besides exit code 0
#   None     output that says the card has no such part: the operation is skipped, not failed
#   Expect   what the capture must have: see Test-TlaCapture in tla\tla_check.ps1
#   Needs    irq = the board that connects the ISA IRQs to INTA#; write = only with -WriteTest;
#            dsp4 = a Sound Blaster 16
#   What     for the reader
# {disk} {sb16} {mem} in Run are filled in by the script.
@{
    Board = @(
        @{ Id = 'config'; Trigger = 'pci-config'; Run = 'alive'; Expect = @{ Pci = 'config read' }; What = 'PCI configuration read of the IT8888' }
    )
    Order = 'picomem', 'gus', 'ne2k', 'fdc', 'sb', 'ide', 'scsi', 'modem', 'io', 'video', 'picogfx'
    Cards = @{
        picomem = @{
            Name = 'PicoMEM'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x86A1 1'; Expect = @{ Kind = 'IOR'; Cs16 = $false }; What = '8-bit port read' }
                @{ Id = 'ior-split'; Trigger = 'isa-ior'; Run = 'in 0x86A0 2'; Expect = @{ Kind = 'IOR'; Cs16 = $false; Min = 2 }; What = '16-bit port read that the IT8888 splits in two for an 8-bit card' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'out 0x86A1 1 0x5A'; Expect = @{ Kind = 'IOW'; Cs16 = $false }; What = '8-bit port write' }
                @{ Id = 'memr'; Trigger = 'isa-memr'; Run = 'mem-read {mem} {mem}'; Expect = @{ Kind = 'MEMR'; Smem = $true }; What = 'memory read below 1 MB, with SMEMR#' }
                @{ Id = 'memw'; Trigger = 'isa-memw'; Run = 'mem-write {mem} 0xA5'; Pass = 'wrote A5, reads A5'; Expect = @{ Kind = 'MEMW'; Smem = $true }; What = 'memory write below 1 MB, with SMEMW#' }
            )
        }
        gus = @{
            Name = 'PicoGUS in GUS mode'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x8246 1'; Expect = @{ Kind = 'IOR'; Cs16 = $false }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'ddma-step-test 1'; Pass = 'end: (\d+) of \1 cycles ran, 0 verify mismatches, no freeze'; Expect = @{ Kind = 'IOW'; Cs16 = $false }; What = '8-bit port write' }
                @{ Id = 'dma8-out'; Trigger = 'isa-dack'; Run = 'ddma-step-test 1'; Pass = 'end: (\d+) of \1 cycles ran, 0 verify mismatches, no freeze'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Dack = 1 }; What = '8-bit DMA, PC to card' }
                @{ Id = 'dma-tc'; Trigger = 'isa-tc'; Run = 'ddma-step-test 1'; Pass = 'end: (\d+) of \1 cycles ran, 0 verify mismatches, no freeze'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Tc = $true }; What = 'the last DMA byte, with TC' }
                @{ Id = 'irq'; Trigger = 'isa-irq5'; Run = 'irq test gus n=20'; Pass = 'IRQ TEST: PASSED'; Needs = 'irq'; Expect = @{ Edge = 'IRQ5'; Inta = $true }; What = 'interrupt' }
            )
        }
        ne2k = @{
            Name = 'NE2000'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x8300 1'; Expect = @{ Kind = 'IOR' }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'dev_ne2k_prom.ps1'; Pass = 'MAC:\s+(?:[0-9A-F]{2}:){5}'; Expect = @{ Kind = 'IOW' }; What = '8-bit port write' }
                @{ Id = 'iow16'; Trigger = 'isa-iow16'; Run = 'dev_ne2k_prom.ps1 -Ram'; Pass = 'buffer RAM OK'; Expect = @{ Kind = 'IOW'; Cs16 = $true }; What = '16-bit port write, with IOCS16#' }
                @{ Id = 'ior16'; Trigger = 'isa-ior16'; Run = 'dev_ne2k_prom.ps1 -Ram'; Pass = 'buffer RAM OK'; Expect = @{ Kind = 'IOR'; Cs16 = $true }; What = '16-bit port read, with IOCS16#' }
                @{ Id = 'irq'; Trigger = 'isa-irq3'; Run = 'irq test ne2k n=20'; Pass = 'IRQ TEST: PASSED'; Needs = 'irq'; Expect = @{ Edge = 'IRQ3'; Inta = $true }; What = 'interrupt' }
            )
        }
        fdc = @{
            Name = 'floppy controller, with a readable disk in the drive'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x87F4 1'; Expect = @{ Kind = 'IOR'; Cs16 = $false }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'dev_fdc_readid.ps1'; Expect = @{ Kind = 'IOW'; Cs16 = $false }; What = '8-bit port write' }
                @{ Id = 'dma8-in'; Trigger = 'isa-dack'; Run = 'fdc-read 0 geom={disk}'; Pass = 'RESULT: OK'; Expect = @{ Kind = 'IOR'; Class = 'DMA'; Dack = 2 }; What = '8-bit DMA, card to PC' }
                @{ Id = 'dma-tc'; Trigger = 'isa-tc'; Run = 'fdc-read 0 geom={disk}'; Pass = 'RESULT: OK'; Expect = @{ Kind = 'IOR'; Class = 'DMA'; Tc = $true }; What = 'the last DMA byte, with TC' }
                @{ Id = 'irq'; Trigger = 'isa-irq6'; Run = 'fdc-read 0 geom={disk}'; Pass = 'RESULT: OK'; Expect = @{ Edge = 'IRQ6' }; What = 'interrupt line' }
                @{ Id = 'dma8-out'; Trigger = 'isa-dack'; Run = 'fdc-write-test cyl=39 head=1 wipe=yes geom={disk}'; Pass = 'RESULT: OK'; Needs = 'write'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Dack = 2 }; What = '8-bit DMA, PC to card' }
            )
        }
        sb = @{
            Name = 'Sound Blaster, set to IRQ 5 and DMA 1'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'sb-step-test 2'; Pass = 'DSP version \d'; Expect = @{ Kind = 'IOR' }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'sb-step-test 2'; Pass = 'DSP version \d'; Expect = @{ Kind = 'IOW' }; What = '8-bit port write' }
                @{ Id = 'dma8-out'; Trigger = 'isa-dack'; Run = 'sb-step-test 7 mode=autoinit session=1 {sb16}'; Pass = 'end: stage 7 done, no freeze'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Dack = 1 }; What = '8-bit DMA, PC to card' }
                @{ Id = 'dma-tc'; Trigger = 'isa-tc'; Run = 'sb-step-test 7 mode=autoinit session=1 {sb16}'; Pass = 'end: stage 7 done, no freeze'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Tc = $true }; What = 'the last DMA byte, with TC' }
                @{ Id = 'irq'; Trigger = 'isa-irq5'; Run = 'sb-step-test 7 mode=autoinit session=1 {sb16}'; Pass = 'end: stage 7 done, no freeze'; Expect = @{ Edge = 'IRQ5' }; What = 'interrupt line' }
                @{ Id = 'dma16-out'; Trigger = 'isa-dack'; Run = 'dma16-test play'; Pass = 'DMA16 PLAY: TRANSFERRED(?!,)'; None = 'CARD HAS NO CHANNEL 5|DRQ5 NOT QUIET'; Needs = 'dsp4'; Expect = @{ Kind = 'IOW'; Class = 'DMA'; Dack = 5 }; What = '16-bit DMA, PC to card' }
                @{ Id = 'dma16-in'; Trigger = 'isa-dack'; Run = 'dma16-test record heard=high'; Pass = 'DMA16 RECORD: PASS'; None = 'CARD HAS NO CHANNEL 5|DRQ5 NOT QUIET'; Needs = 'dsp4'; Expect = @{ Kind = 'IOR'; Class = 'DMA'; Dack = 5 }; What = '16-bit DMA, card to PC' }
            )
        }
        ide = @{
            Name = 'IDE port of a Sound Blaster, with its drive'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'ide-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR' }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'ide-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOW' }; What = '8-bit port write' }
                @{ Id = 'ior16'; Trigger = 'isa-ior16'; Run = 'ide-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR'; Cs16 = $true }; What = '16-bit port read, with IOCS16#' }
            )
        }
        scsi = @{
            Name = 'SCSI card (UMAX UDS-IS11), with its drive'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'scsi-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR' }; What = 'port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'scsi-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOW' }; What = 'port write' }
                @{ Id = 'ior16'; Trigger = 'isa-ior16'; Run = 'scsi-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR'; Cs16 = $true }; What = '16-bit port read, with IOCS16#' }
            )
        }
        modem = @{
            Name = 'modem'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'modem-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR' }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'modem-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOW' }; What = '8-bit port write' }
            )
        }
        io = @{
            Name = 'serial/parallel or multi-I/O card'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'io-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOR' }; What = '8-bit port read' }
                @{ Id = 'iow'; Trigger = 'isa-iow'; Run = 'io-test'; Pass = 'RESULT: PASS'; Expect = @{ Kind = 'IOW' }; What = '8-bit port write' }
            )
        }
        video = @{
            Name = 'SerdaVision'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x87DA 1'; Expect = @{ Kind = 'IOR'; Cs16 = $false }; What = '8-bit port read' }
                @{ Id = 'memr-high'; Trigger = 'isa-memr'; Run = 'mem-read 0xC0000 0xC000F'; Expect = @{ Kind = 'MEMR'; Smem = $false }; What = 'memory read above 1 MB, MEMR# alone' }
            )
        }
        picogfx = @{
            Name = 'PicoGFX'
            Ops = @(
                @{ Id = 'ior'; Trigger = 'isa-ior'; Run = 'in 0x86A0 1'; Expect = @{ Kind = 'IOR'; Cs16 = $false }; What = '8-bit port read' }
            )
        }
    }
}

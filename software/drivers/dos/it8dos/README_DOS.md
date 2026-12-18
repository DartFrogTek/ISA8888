# IT8888 DOS bring-up utility

This is a DOS-side port of the current Windows/KMDF IT8888 VDMA/DDMA bring-up code.
It is intentionally a **plain DOS test utility/library**, not a resident driver yet.

## What was ported

From the Windows source, this DOS version keeps the parts that matter under DOS:

- raw PCI config access through `0xCF8/0xCFC`
- IT8888 vendor/device scan for `1283:8888`
- PCI command enable: I/O, memory, bus master
- IT8888 default DDMA config writes:
  - `cfg40 = 0x83918381`
  - `cfg44 = 0x83B183A1`
  - `cfg48 = 0x83D30000`
  - `cfg4C = 0x83F383E3`
  - `cfg50 = 0x01FFF023`
  - `cfg54 = 0x8C003F3F`
- DDMA base refresh from config `0x40/0x44/0x48/0x4C`
- direct port I/O read/write
- DDMA arm/start/poll/clear/probe
- virtual 8237 state capture helpers from the Win10 `vdma8237.c`
- PCI-to-PCI bridge I/O window programming helper, equivalent to the Windows `IOCTL_IT8888_BRIDGE_IOWIN` path

## What was removed

The Windows-only pieces are gone:

- KMDF/WDM device creation
- IOCTL queue
- WDF common buffers
- interrupt object / wait queue
- Windows resource mapping and bus interface
- kernel trace ring

In DOS, the process can directly touch PCI config space and I/O ports, and the DMA buffer can be conventional memory, so the design is much flatter.

## Build

after running `Build Environment.lnk` and inside the watcom build env:

original sequence:
```
build_watcom.bat
copy_to_dosfiles.bat
run_dosbox_it8dos.bat
```

rapid testing:
```
build_and_copy.bat
run_dosbox_it8dos.bat
```

or simply:
```
build_copy_run.bat
```

after dosbox is up and running execute 
`it8dos info`

Recommended compiler: Open Watcom C/C++.

---

```bat
build_watcom.bat
```

Equivalent command:

```bat
wcl -ml -3 -bt=dos -fe=it8dos.exe dosmain.c dos_pci.c dos_io.c dos_dma.c dos_ddma.c dos_vdma.c dos_svc.c dos_sim.c
```

Use real DOS or DOS 7/Win9x DOS mode first. DOSBox will not work for real hardware unless you are running on a DOSBox fork with real PCI/port passthrough.

## Basic test sequence

Find the bridge:

```bat
it8dos info
```

Apply the known working IT8888 default init:

```bat
it8dos init
```

Probe DDMA channel 1 register window:

```bat
it8dos ddmaprobe 1
```

Do a basic DDMA arm without starting hardware-side card activity:

```bat
it8dos ddmaarm 1 2 4096
```

Start/unmask after arming:

```bat
it8dos ddmastart 1 2 4096
```

Direction values:

- `1` = ISA device writes to RAM, 8237 write/device-to-memory-ish
- `2` = RAM writes to ISA device, 8237 read/memory-to-device-ish

Default flags for `ddmaarm/ddmastart` are:

```c
IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK
```

## Bridge I/O window helper

If your PCIe-to-PCI bridge is not forwarding the high alias range, use:

```bat
it8dos bridge <bus> <dev> <fn> 8000 8fff
```

Example shape only:

```bat
it8dos bridge 00 1c 00 8000 8fff
```

Use the actual upstream PCI-to-PCI bridge BDF, not necessarily the IT8888 BDF.

## Build from PowerShell

```powershell
cd C:\Users\<you>\Documents\GitHub\ISA8888\software\drivers\dos\it8dos
.\build.ps1
```

The first run asks for the Open Watcom folder and keeps the answer in `build\watcom-path.txt`. Press Enter for `tools\watcom` in the repository (ignored by git). If the folder has no Open Watcom, the script offers to download the Open Watcom 2.0 snapshot (about 150 MB) and unpack it there. `-Watcom <folder>` picks another folder, `-Clean` rebuilds from scratch. The output is `dist\it8dos.exe`. Works in Windows PowerShell 5.1 and PowerShell 7.

## GUS upload on the portable service (gussetup, gusup)

`gusup` is the first user of `software/core/hw/service_hw.c` on hardware: the same backend the DOSBox-X bridge uses on Windows, here straight on the IT8888 with no driver. It runs the sequence of `it8888ctl gus-ddma-tone-test` and the bridge's GUS upload: buffer filled, DRAM test, arm + start channel 1, GF1 kick (42h, 41h = 01h), off the bus for the expected time, poll 41h bit 6, finish at once, then a PIO read-back of every byte. Not yet run on the card.

Boot real DOS (not DOSBox, not a Windows DOS box) with the PicoGUS in GUS mode, then:

```bat
it8dos clock
it8dos path
it8dos gussetup
it8dos gusup
```

- `clock` checks the microsecond clock (PIT) against the BIOS tick: it should print about 219700 us.
- `path` finds the IT8888, the PCI bridge above it and the root port above that, and prints their I/O windows and the IT8888 decode windows. It writes nothing.
- `gussetup` does, once per boot, what Windows does before a GUS run: the IT8888 default init, I/O window 8000h-8FFFh on the root port and then the bridge, bus master on both, and the decode windows cfg5C = E3008340 (GF1 at 8340h) and cfg60 = E4008240 (240h at 8240h). If the boot is set up already it writes nothing: never set up twice in one boot (on Windows a second init with a bridge window froze the PC).
- `gusup [bytes] [dram_addr]` uploads 8192 bytes to DRAM 100h by default (at most 32768, address 16-byte aligned) and checks every byte. It refuses before arming anything if the path is not set up or the GUS DRAM does not answer (an unmasked channel with no card on it froze the PC). It prints the TC time, what the finish saw (cfg04, retries, cfg54) and the slowest bus access. Exit code 0 = verified.

If `gusup` says the IT8888 does not answer after the finish, power off before the next run.

## Without a card: -sim and DOSBox-X

`-sim` runs a command on a simulated machine (`dos_sim.c`) in place of the real ports, so `path`, `gussetup` and `gusup` can be run in DOSBox or DOSBox-X to catch crashes and wrong output before a real DOS boot. Only the PIT and the interrupt controller are real; every PCI config and card port goes to the simulation: root port 00:1C.3, the IT8893 bridge at 03:00.0, the IT8888 at 04:08.0, its DDMA window, and a GF1 with 64 KiB of DRAM whose DMA copies from the real DOS buffer and reports terminal count after the time 110 KB/s takes.

The simulated machine lasts one it8dos run, so join commands with ` + ` (each runs only if the one before succeeded):

```bat
it8dos -sim path + gussetup + gussetup + gusup + gusup 32768 0x8000
it8dos -sim:notc gussetup + gusup
it8dos -sim:nocard gussetup + gusup
it8dos -sim:gone gussetup + gusup
it8dos -sim:slow gussetup + gusup 4096
```

| Mode | The simulation | What `gusup` should print |
|---|---|---|
| `ok` (default) | everything answers | `verify ...: 0 mismatches -> OK`, exit 0 |
| `notc` | the GF1 never reports terminal count | `no TC` after 3000 ms, channel finished, exit 7 |
| `nocard` | nothing at the GUS ports | `read FF/FF, want 55/AA ... Nothing armed.`, exit 4 |
| `gone` | the IT8888 stops answering config reads after the finish | 20 retries, `IT8888 NOT ANSWERING`, exit 6 |
| `slow` | each 41h read takes 25 ms | `no TC (a 41h poll was slow)`, exit 7 |

From PowerShell, with the DOSBox-X that `software\emulators\dosbox-x\build.ps1` built (any DOSBox works, since `-sim` touches no card port):

```powershell
cd C:\Users\<you>\Documents\GitHub\ISA8888\software\drivers\dos\it8dos
& "..\..\..\emulators\dosbox-x\upstream\bin\x64\Release SDL2\dosbox-x.exe" -c "mount c dist" -c "c:" -c "it8dos -sim path + gussetup + gusup"
```

The simulation found one real bug before any hardware run: in DOSBox the PIT counter can reload before the timer interrupt shows up, so a clock read came out 55 ms early. `service_hw` took the step back as a 32-bit wrap (71 minutes ahead) and `gusup` reported a slow poll. The DOS clock and `service_hw` now hold the time on a step back.

## Important limitation

The command-line `ddmaarm/ddmastart` commands allocate a DOS buffer, arm/start, print status, then exit. That is useful for low-level register testing, but a real card transfer needs the ISA device programmed while the buffer still exists. For GUS/PicoGUS, the next step is adding a specific command that:

1. allocates the DOS DMA buffer,
2. fills it with sample data,
3. programs the GUS/PicoGUS GF1 registers,
4. arms IT8888 DDMA,
5. triggers the card-side DMA request,
6. polls/completes,
7. optionally verifies RAM/card contents.

This source is structured so that command can be added in `dosmain.c` without touching the low-level library.

---

- The PCI bus scan loop now uses `unsigned int` loop counters. The old `u8 bus; bus < 256` loop never terminated because an 8-bit value can never become 256. In DOSBox this made `it8dos init` appear to do nothing.
- The build uses `-3` because PCI config access uses 32-bit port I/O through `0xCF8/0xCFC`, so a 386+ real-mode target is the correct baseline.
- `dos_dma.c` includes `<malloc.h>` for `_fmalloc/_ffree`.

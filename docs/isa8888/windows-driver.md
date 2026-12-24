# Windows 10 driver: build, sign, install

The Windows 10 driver is `it8888vdma` (KMDF). It owns the IT8888 PCI device (`PCI\VEN_1283&DEV_8888`) and gives user mode port I/O, a DMA buffer below 16 MB and IT8888 DDMA through IOCTLs. `it8888ctl` is its command-line tool.

Source: [`software/drivers/windows/win10-kmdf/it8888vdma`](../../software/drivers/windows/win10-kmdf/it8888vdma).

## What you need

- Windows 10 x64.
- Visual Studio 2022 with the C++ workload and the Windows Driver Kit (WDK) for Windows 10/11.
- Test-signing mode. The driver is test-signed only; there is no Microsoft-signed build.

## 1. Turn on test-signing (once)

From an elevated prompt:

```bat
software\drivers\windows\win10-kmdf\it8888vdma\scripts\enable_testsigning_admin.bat
```

Reboot. Windows shows "Test Mode" on the desktop while it is on. `disable_testsigning_admin.bat` turns it off again (the driver then stops loading).

## 2. Build, sign and install

From an elevated Developer PowerShell in `software\drivers\windows\win10-kmdf\it8888vdma`:

```bat
.\install_rebuild_it8888vdma_signed.bat Debug x64
```

This builds the driver and `it8888ctl`, makes a test certificate if there is none, signs the package, installs it and stages everything in `dist\Debug_x64\`. Every script in `tests\` and in `software\emulators\dosbox-x\run\` runs `dist\Debug_x64\it8888ctl.exe`.

Check it:

```bat
.\dist\Debug_x64\it8888ctl.exe info
.\dist\Debug_x64\it8888ctl.exe dumpcfg
```

## Sleep and Fast Startup

Turn Fast Startup off: Control Panel, Power Options, "Choose what the power buttons do". With it on, "Shut down" is a kind of hibernation, and the card scripts ask for `recover.ps1` or a complete shutdown (`shutdown /s /t 0`).

In sleep and hibernation the slot loses its power, so the card setup is gone. From version 0.6 the driver notices, refuses every card access (error 1167, `it8888ctl state` says POWER LOST) and sends nothing to the bus. Run `software\testbed\recover.ps1` to set the card up again, or power off. On 2026-12-24 the M93p slept once, the driver noticed, and `recover.ps1` set all three cards up again; a full regression run passed after it. Windows reported that wake-up as a return from hibernation (boot type 2). Fast Startup has not been tried.

## Floppy driver

`software/drivers/windows/win10-kmdf/dftfdc` is the separate floppy controller driver used during bring-up. It binds to the same PCI device, so only one of the two can be installed at a time. It is being replaced by a floppy function driver on top of it8888vdma that shows the drive as A: or B:. See its README.

Next: [bring up the card](bring-up.md).

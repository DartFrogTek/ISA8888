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

## Floppy driver

`software/drivers/windows/win10-kmdf/dftfdc` is the separate floppy controller driver used during bring-up. It binds to the same PCI device, so only one of the two can be installed at a time. It is being replaced by a floppy function driver on top of it8888vdma that shows the drive as A: or B:. See its README.

Next: [bring up the card](bring-up.md).

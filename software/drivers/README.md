# software/drivers

One folder per operating system and driver model. Each driver reaches the hardware through `software/core` (as the extraction in `software/core/README.md` goes on) and adds only what its OS needs: binding, I/O to user mode, install.

| Folder | What | State |
| --- | --- | --- |
| `windows/win10-kmdf/it8888vdma` | Windows 10 KMDF driver for the IT8888 and its tool `it8888ctl` | working: port I/O, DDMA, DMA buffer, safety rules |
| `windows/win10-kmdf/dftfdc` | Windows 10 floppy controller driver used in bring-up | to be replaced by a floppy function driver on it8888vdma |
| `dos/it8dos` | DOS tool (Open Watcom): PCI setup, port I/O, DDMA from real DOS | working |

A new platform gets its own folder (`windows/win9x-vxd`, `linux/...`) with a README saying how to build and install it. Build output never goes into git.

Windows drivers are test-signed only: see `docs/isa8888/windows-driver.md`.

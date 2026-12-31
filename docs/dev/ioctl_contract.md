# IOCTL contract summary

The contract is `software/drivers/windows/win10-kmdf/it8888vdma/driver/public.h`. This page is a map of it; the header is the reference.

## Version

`IOCTL_IT8888_GET_VERSION` (no bus cycle, any handle) returns `IT8888_VERSION`: the contract the driver was built with (`Contract`), the oldest contract it still serves (`ContractOldest`), the driver version and its feature bits. A program built against contract C works with the driver when `ContractOldest <= C <= Contract` (`IT8888_CONTRACT_OK`).

- The win32 backend (DOSBox-X) checks at open and refuses a driver outside that range, or one that predates the check, before anything reaches the card. It logs the driver line on success.
- `it8888ctl version` prints both sides and exits 1 on a mismatch.
- Every change to `public.h` that a caller can notice bumps `IT8888_CONTRACT_VERSION`. A change that breaks older callers also raises `IT8888_CONTRACT_OLDEST`.

| Contract | Change |
| --- | --- |
| 1 | `IOCTL_IT8888_GET_VERSION` added. Everything before it is contract 0. |
| 2 | `IOCTL_IT8888_GET_ASPM` and `IOCTL_IT8888_SET_ASPM` added (feature bit 4000h). Callers built for contract 1 still work. |
| 3 | `IOCTL_IT8888_GET_CARD` (feature bit 8000h) and `IOCTL_IT8888_SET_CHANNELS` (10000h) added. Older callers still work. |
| 4 | `IOCTL_IT8888_MEM_MAP`, `IOCTL_IT8888_MEM_READ` and `IOCTL_IT8888_MEM_WRITE` added (feature bit 20000h). Older callers still work. |
| 5 | `IOCTL_IT8888_RECOVER`, `IT8888_CFG_FLAG_KEEP_SPEED`, the state flag `POWER_LOST` and three counters in `IT8888_STATE` added (feature bits 40000h and 80000h). After sleep or a Fast Startup the hardware IOCTLs fail with `ERROR_DEVICE_NOT_CONNECTED` (1167). Callers built for contracts 1 to 4 still work. |
| 6 | `IOCTL_IT8888_IRQ_FIND`, `IRQ_SET`, `IRQ_ARM`, `IRQ_DISARM` and `IRQ_INFO` added (feature bit 100000h). Older callers still work. |
| 7 | `IRQ_ARM` flag `IT8888_IRQ_GENERIC` and `IOCTL_IT8888_IRQ_RESUME` added (feature bit 200000h). Older callers still work. |
| 8 | `MEM_MAP` flag `IT8888_MEM_LOW` added (feature bit 400000h). `First` and `Last` are inputs with it. Older callers still work, but see no ISA memory in a boot that uses it. |

## PCI/config/I/O

- `IOCTL_IT8888_GET_INFO`
- `IOCTL_IT8888_CFG_READ`
- `IOCTL_IT8888_CFG_WRITE`
- `IOCTL_IT8888_PORT_READ`
- `IOCTL_IT8888_PORT_WRITE`
- `IOCTL_IT8888_INIT_DEFAULT`

## Several cards

Each card has its own device and its own driver state (owner, DMA, safety record, channel mask). The first card is `\\.\IT8888VDMA`, the next ones `\\.\IT8888VDMA2` to `\\.\IT8888VDMA8`. Each gets its own 4 KB port block: 8000h for the first, the next free one for the others.

- `IOCTL_IT8888_GET_CARD` (driver state only, any handle): the card's number, where it is (root port, the bridge above it, bus/device/function), its port block and its channel mask.
- `IOCTL_IT8888_SET_CHANNELS`: which DMA channels this card may unmask, at once; optionally also stored for the next driver start. Refused while a channel is armed or abandoned, and for channel 4.
- Config calls (`PCI_CFGRW`, `BRIDGE_IOWIN`) refuse the other card's PCI bus and port block with error 487.

`isa8888_win32_open` and it8888ctl take the card from the environment variable `IT8888_CARD` (its number, its root port such as `28.3`, or its adapter: `asm1083`, `it8893`). With several cards and no choice they refuse and list the cards.

## ISA memory

Bytes at ISA A0000h-FFFFFh, for cards with a BIOS or RAM. No card with memory tried yet.

- `IOCTL_IT8888_MEM_MAP`: which 1 MB PCI block (at a multiple of 16 MB) reaches ISA 000000h-0FFFFFh. `HostBase` 0 only reads back what is mapped. The IT8888's memory window (config 70h) and the bridges' memory windows must already be open there (`it8888ctl mem-open`). The driver checks this and refuses with error 487 if not, so a wrong value cannot reach another device or RAM. The mapping lasts until the driver restarts.
- `IT8888_MEM_LOW` in `MEM_MAP`: a part of C0000h-DFFFFh at its own address instead, for 8-bit cards (`it8888ctl mem-open low`; passed on the M93p with a PicoMEM). Refused with 487 also when another ISA8888 has one, and with `ERROR_BUSY` (170) when the DMA buffer is below 1 MB.
- `IOCTL_IT8888_MEM_READ`, `IOCTL_IT8888_MEM_WRITE`: up to 4096 bytes in accesses of 1, 2 or 4 bytes. Address and count must be multiples of the width.

## DMA buffer

- `IOCTL_IT8888_DMA_ALLOC`
- `IOCTL_IT8888_DMA_FREE`
- `IOCTL_IT8888_DMA_INFO`

## VDMA8-like virtual 8237

- `IOCTL_IT8888_8237_RESET`
- `IOCTL_IT8888_8237_OUT`
- `IOCTL_IT8888_8237_IN`
- `IOCTL_IT8888_8237_SNAPSHOT`
- `IOCTL_IT8888_8237_PREPARE`

## IT8888 DDMA hardware

- `IOCTL_IT8888_DDMA_ARM`
- `IOCTL_IT8888_DDMA_START`
- `IOCTL_IT8888_DDMA_POLL`
- `IOCTL_IT8888_DDMA_STATUS`
- `IOCTL_IT8888_DDMA_CLEAR`

## Automatic ASPM

- `IOCTL_IT8888_GET_ASPM` (driver state only, any handle)
- `IOCTL_IT8888_SET_ASPM`

## IRQ/trace/recovery

- `IOCTL_IT8888_IRQ_STATUS`
- `IOCTL_IT8888_IRQ_ACK`
- `IOCTL_IT8888_WAIT_IRQ`. It, `IRQ_STATUS` and `IRQ_RESUME` do not wait behind other calls, and other calls do not wait behind them (since 0.7.3)
- `IOCTL_IT8888_IRQ_FIND`, `IOCTL_IT8888_IRQ_SET`: the interrupt number of the slot, from the firmware's tables, and whether the driver asks Windows for it at the next start of its second device `ROOT\IT8888IRQ` (`it8888ctl irq on` makes it)
- `IOCTL_IT8888_IRQ_ARM`, `IOCTL_IT8888_IRQ_DISARM`, `IOCTL_IT8888_IRQ_INFO`: connect it for one card, and how many arrived. Needs the board that pulls the slot's INTA# from the ISA IRQs
- `IT8888_IRQ_GENERIC` in `IRQ_ARM`: the driver does not know the card and never touches it. It switches the interrupt line off when a card asks and wakes `WAIT_IRQ`; `IOCTL_IT8888_IRQ_RESUME` switches it on again when the caller has served the card. DOSBox-X uses this (`hardware irq`)
- `IOCTL_IT8888_TRACE_GET`
- `IOCTL_IT8888_TRACE_CLEAR`
- `IOCTL_IT8888_PANIC_RESET`
- `IOCTL_IT8888_CLEAR_ERRORS`
- `IOCTL_IT8888_RECOVER` (resets the slot, the IT8888 and the ISA cards; works while the driver refuses everything else)

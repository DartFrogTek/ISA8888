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
- `IOCTL_IT8888_WAIT_IRQ`
- `IOCTL_IT8888_TRACE_GET`
- `IOCTL_IT8888_TRACE_CLEAR`
- `IOCTL_IT8888_PANIC_RESET`
- `IOCTL_IT8888_CLEAR_ERRORS`

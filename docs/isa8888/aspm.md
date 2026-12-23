# Automatic ASPM (experiment)

Status, 2026-12-23: `aspm_auto_test.ps1` passed on the M93p (IT8893 adapter, PicoGUS in GUS mode): 7.09 µs per read with ASPM on, 3.44 µs in automatic mode, 300 switches with none failed, slowest switch 84 µs. Doom ran 3 minutes with 14,058 DMA uploads, no failed switch, no slow access. Off unless you turn it on.

## What it is for

With PCIe ASPM on, the link to the card sleeps between accesses, and waking it doubles the time of a port access: about 7.0 µs instead of 3.5 µs per 8-bit access on the ThinkCentre M93p ([measurements](../dev/DOSBOX_BRIDGE_DESIGN.md)). With ASPM off all the time, the PC may use more power when idle. One try on the M93p (2026-12-23, Kill A Watt, CPU load about 1 %, lowest watts in each 20 s, switching every 20 s): 23, 27, 23, 27 W with ASPM on and 27, 27, 27, 27 W with it off. That hints at up to 4 W saved some of the time, but eight readings don't prove it.

Automatic mode does both: the driver turns ASPM off while the card is in use and puts it back when the card is quiet.

## Use

```bat
it8888ctl aspm auto                      turn it on: busy=0 idle=1000
it8888ctl aspm auto busy=500 idle=5000   turn it on, or change it, with your own times
it8888ctl aspm auto show                 state and counters; works while DOSBox-X has the card
it8888ctl aspm auto off                  stop and put ASPM back
```

| Setting | Meaning | Range |
|---|---|---|
| `busy` | how long the card is in use before ASPM goes off. 0 = before the first access | 0-600000 ms |
| `idle` | how long the card is quiet before ASPM comes back on | 1-600000 ms |

| | Back on fast | Back on slow |
|---|---|---|
| **Off fast** | `busy=0 idle=20` | `busy=0 idle=5000` |
| **Off slow** | `busy=500 idle=20` | `busy=500 idle=5000` |

- `idle` also decides what counts as one spell of use. With `busy=500 idle=20`, any pause over 20 ms starts the 500 ms again, so light traffic never turns ASPM off.
- Windows rounds `idle` up to its clock tick, usually 15.6 ms.
- The setting lasts until the driver restarts or the PC reboots. Set it before DOSBox-X starts, since only one program can control the card at a time.
- The run and test scripts still do `aspm off` by default. With automatic mode on, the driver puts ASPM back at the next quiet spell. Without it, pass `-KeepAspm` or the BIOS setting is lost until a reboot.

## Rules in the driver

- It changes only the two ASPM bits of the one root port above the card, and only between off and the value it found.
- It never switches while a DMA channel is live or abandoned, or after a slow access stop. A live channel counts as use.
- After a card write it waits for a card read and the 10 ms gap (rule 6). If a program's last access was a write, ASPM stays off until the next read (`it8888ctl in 0x8246 1` for the GUS); `aspm auto show` counts that under "card write". DOSBox-X ends with such a write, so `dev_gus_doom.ps1` does that read after it closes. `writes=ignore` drops this rule. The freeze behind rule 6 was seen with config access to the IT8888 after Sound Blaster writes, never with the root port, but this case is untested.
- It puts the value back when automatic mode is turned off and when the driver stops, unless a channel is live or abandoned or a slow access stopped the card.
- If a switch does not take, automatic mode stops itself and says so.
- Behind an ASM1083/1085 it refuses to turn on: that chip has no ASPM.

## Tests

**Setup needed:** IT8893 adapter (not the ASM1083) and the PicoGUS in GUS mode. Behind the ASM1083 automatic mode refuses to turn on. Save your work first.

### 0. Build and install (once)

Close DOSBox-X. In PowerShell as administrator:

```powershell
Set-ExecutionPolicy -Scope Process Bypass -Force
cd C:\Users\Neptune\Documents\GitHub\ISA8888\software\drivers\windows\win10-kmdf\it8888vdma
.\install_rebuild_it8888vdma_signed.ps1 -Configuration Debug -Platform x64
shutdown /s /t 0
```

Switch off at the wall for 30 s, then boot. A restart is not enough after an install. DOSBox-X does not need a rebuild.

### 1. Card setup (first, after every power-on)

In PowerShell as administrator. Keep this window for the tests below.

```powershell
Set-ExecutionPolicy -Scope Process Bypass -Force
$root = "C:\Users\Neptune\Documents\GitHub\ISA8888\software"
$ctl = "$root\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$run = "$root\emulators\dosbox-x\run"
cd $root\drivers\windows\win10-kmdf\it8888vdma\tests
& $ctl bridge-path
& $ctl aspm auto show
& "$run\dev_gus_doom.ps1" -SetupOnly -KeepAspm
& $ctl aspm show
```

Go on only if `bridge-path` does not list an ASM1083/1085 and `aspm show` says `ASPM=1`, `2` or `3`, not `0`.

### 2. Automatic test (about 1 minute, no DMA)

```powershell
.\aspm_auto_test.ps1
```

Expect `RESULT: all passed`. The log is `aspm-auto-test-*.log` in the same folder. Longer: `.\aspm_auto_test.ps1 -Cycles 2000`.

### 3. The four timings by hand

Off fast, back on fast. Expect `turned off 1, put back 1`:

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=0 idle=20
& $ctl in 0x8246 1
Start-Sleep 1
& $ctl aspm auto show
```

Off fast, back on slow. Expect `turned off 1, put back 0`, then `put back 1`:

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=0 idle=5000
& $ctl in 0x8246 1
Start-Sleep 1
& $ctl aspm auto show
Start-Sleep 6
& $ctl aspm auto show
```

Off slow, back on fast. Expect `turned off 0` after one read, then at least 1 after steady traffic:

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=500 idle=20
Start-Sleep 1
& $ctl in 0x8246 1
& $ctl aspm auto show
& $ctl io-timing 20000
& $ctl in 0x8246 1
Start-Sleep 1
& $ctl aspm auto show
```

Off slow, back on slow. Expect `turned off 1, put back 0`, then `put back 1`:

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=500 idle=5000
$end = (Get-Date).AddSeconds(1.5)
while ((Get-Date) -lt $end) { & $ctl in 0x8246 1 | Out-Null }
& $ctl aspm auto show
Start-Sleep 6
& $ctl aspm auto show
```

Then turn it off:

```powershell
& $ctl aspm auto off
```

### 4. Doom (uses DMA; only if test 2 passed)

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=0 idle=1000 writes=wait
& "$run\dev_gus_doom.ps1" -KeepAspm
```

If the setup in step 1 printed a NOTE that the driver was (re)installed after this boot started (it does after changing adapters), shut down fully and repeat step 1 first: the script uses no DMA on that boot.

Play a few minutes, quit Doom and close the DOSBox-X window. Then:

```powershell
& $ctl aspm auto show
& $ctl safety
& $ctl aspm auto off
```

Expect `failed 0`, `slow 0` and `ASPM left on`.

### 5. `writes=ignore` (only if test 4 leaves ASPM off with a "card write" count)

This skips a safety wait and could freeze the PC.

```powershell
& $ctl aspm auto off clear=counts
& $ctl aspm auto busy=0 idle=1000 writes=ignore
& "$run\dev_gus_doom.ps1" -KeepAspm
```

After closing DOSBox-X:

```powershell
& $ctl aspm auto show
& $ctl safety
& $ctl aspm auto off
```

### 6. Idle power (needs a wall power meter)

Only the PC's power cable on the meter. Leave the PC alone until the watts stop falling: Windows background work hides the difference, and slow drift makes long waits useless, so this switches every 20 s. Note the lowest watts after each line.

```powershell
1..4 | ForEach-Object {
  & $ctl aspm restore | Out-Null; [console]::Beep(500,300); Write-Host "$_  ASPM ON"; Start-Sleep 20
  & $ctl aspm off     | Out-Null; [console]::Beep(1000,300); Write-Host "$_  ASPM OFF"; Start-Sleep 20
}
& $ctl aspm restore
```

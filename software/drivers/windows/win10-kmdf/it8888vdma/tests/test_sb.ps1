# Keep high bridge window
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" bridge-open

# Map PicoGUS control
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" cfgwrite 0x60 4 0xe20081d0

# Request SB_MODE = 5
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0xCC
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0x03
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D2 1 0x05

# Save settings, then reboot PicoGUS
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0xCC
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0xE1
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D2 1 0xFF

& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0xCC
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D0 1 0xE2
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" out 0x81D2 1 0xFF
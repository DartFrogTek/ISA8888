& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" info
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" dma-alloc 65536
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" dma-info

& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vreset
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x0C 0x00
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x02 0x00
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x02 0x34
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x03 0xFF
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x03 0x0F
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x83 0x12
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x0B 0x49
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vout 0x0A 0x01
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" vsnap

& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" ddma-arm 1 2 0 4096 0x1
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" ddma-status
& "$PSScriptRoot\..\dist\Debug_x64\it8888ctl.exe" trace
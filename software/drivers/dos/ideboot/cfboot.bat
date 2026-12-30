@echo off
set PATH=C:\
prompt $p$g
echo.
echo DOS runs from the disk on the ISA8888. This is C:, the stick is another letter.
echo id8888 /s (IDE) or hd8888 /s (SCSI) shows what the disk did so far.
rem regress ide on the stick: once, not again if the test stops the PC
if not exist c:\idetest.bat goto end
if exist c:\idego.bat del c:\idego.bat
ren c:\idetest.bat idego.bat
idego
:end

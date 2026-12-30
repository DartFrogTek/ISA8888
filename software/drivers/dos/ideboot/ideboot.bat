@echo off
rem Starts the PC from the CompactFlash card or hard disk on the IDE port of a card on the
rem ISA8888, such as a Sound Blaster's.  Type it on the DOS stick, before any driver.
rem   ideboot          if the disk has no DOS yet, DOS and the drivers are copied to it first
rem   ideboot new      copies them again, for newer versions
rem   ideboot test     the same and the games, and the disk's DOS goes on with the test: regress ide
rem   scsiboot, scsiboot new    the same with the disk on a SCSI card (ideboot scsi)
rem The disk needs a DOS partition: dev_ide.ps1 -Format or dev_scsi.ps1 -Format makes it, in Windows.
c:
cd \
set HD=
set DRV=id8888
set KIND=
if "%1"=="scsi" set DRV=hd8888
if "%1"=="scsi" set KIND=scsi
if "%1"=="scsi" shift
if "%1"=="ide" shift
it8dos setup %KIND%
if errorlevel 1 goto nosetup
rem a SCSI disk from before 2026-12-29 has no start code yet; its files stay
if "%KIND%"=="scsi" hd8888 /sys
%DRV%
if errorlevel 1 goto nodisk
%DRV% /set > setcf.bat
call setcf
del setcf.bat
if "%HD%"=="" goto nodisk
if "%1"=="new" goto copy
if "%1"=="test" goto copy
if "%1"=="NEW" goto copy
if exist %HD%\kernel.sys goto boot
:copy
echo Copying DOS and the drivers to %HD% ...
for %%f in (*.exe *.bat *.dll *.com) do copy /y %%f %HD%\ > nul
copy /y cfboot\*.* %HD%\ > nul
if not exist %HD%\kernel.sys goto nocopy
if not exist %HD%\command.com goto nocopy
if exist %HD%\idetest.bat del %HD%\idetest.bat
if not "%1"=="test" goto boot
if exist games2hd.bat call games2hd %HD%
if exist regide.txt copy /y regide.txt %HD%\ > nul
echo regide go %DRV% %2 %3 %4 > %HD%\idetest.bat
:boot
%DRV% /u
if errorlevel 1 goto end
%DRV% /boot
goto end
:nosetup
echo The card setup failed: see above. Nothing was started.
goto end
:nodisk
echo No disk to start from: see above.
goto end
:nocopy
echo The files did not all reach the disk. Is there a folder CFBOOT on the stick? copy_to_stick.bat makes it.
:end
set DRV=
set KIND=

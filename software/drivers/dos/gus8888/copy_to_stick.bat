@echo off
rem Copies the drivers, the tests and the games to a DOS stick that starts by itself (Rufus, FreeDOS).
rem   copy_to_stick.bat E:
rem It only adds files, and writes over older copies of the same ones.
setlocal
cd /d "%~dp0"
set TO=%~1
if "%TO%"=="" (
  echo Which drive is the stick? For example: copy_to_stick.bat E:
  exit /b 1
)
set TO=%TO:~0,1%:
if /I "%TO%"=="%SystemDrive%" (
  echo %TO% is the Windows drive, not a stick.
  exit /b 1
)
if not exist %TO%\COMMAND.COM (
  echo %TO% has no COMMAND.COM: this is not a DOS stick.
  exit /b 1
)
set MISSING=
for %%f in (gus8888.exe gustest.exe gusflop.exe gusflop4.exe pgtest.exe pgtest4.exe sbtest.exe sbtest4.exe regplan.exe gus16.exe gustest2.exe sbtest2.exe dos4gw.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do if not exist dist\%%f (
  echo Missing: dist\%%f
  set MISSING=1
)
for %%f in (it8dos.exe fd8888.exe ne8888.exe nettest.exe hd8888.exe id8888.exe rd8888.exe hdtest.exe cd8888.exe cdtest.exe) do if not exist ..\it8dos\dist\%%f (
  echo Missing: ..\it8dos\dist\%%f
  set MISSING=1
)
if defined MISSING (
  echo Build first: ..\it8dos\build.ps1 builds all of them.
  exit /b 1
)
rem a program from before the last change of its source would be tested in place of the new one
powershell -NoProfile -Command "$c='..\..\..\core'; $new=@(Get-ChildItem *.c,*.h,*.asm,..\it8dos\*.c,..\it8dos\*.h; Get-ChildItem $c\cards,$c\hw,$c\fdc,$c\include -Recurse -Include *.c,*.h) | Sort-Object LastWriteTime | Select-Object -Last 1; $old=@(foreach ($f in 'gus8888','gustest','gusflop','gusflop4','pgtest','pgtest4','sbtest','sbtest4','regplan','gus16','gustest2','sbtest2') { Get-Item dist\$f.exe }; foreach ($f in 'it8dos','fd8888','ne8888','nettest','hd8888','id8888','rd8888','hdtest','cd8888','cdtest') { Get-Item ..\it8dos\dist\$f.exe }) | Sort-Object LastWriteTime | Select-Object -First 1; if ($old.LastWriteTime -lt $new.LastWriteTime) { Write-Host ('Old program: ' + $old.Name + ' is from before the last change of ' + $new.Name + '.'); exit 1 }"
if errorlevel 1 (
  echo Nothing was copied. Build first: ..\it8dos\build.ps1 builds all of them.
  exit /b 1
)

for %%f in (gus8888.exe gustest.exe gusflop.exe gusflop4.exe pgtest.exe pgtest4.exe sbtest.exe sbtest4.exe regplan.exe gus16.exe gustest2.exe sbtest2.exe dos4gw.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do (
  copy /y dist\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
for %%f in (it8dos.exe fd8888.exe ne8888.exe nettest.exe hd8888.exe id8888.exe rd8888.exe hdtest.exe cd8888.exe cdtest.exe) do (
  copy /y ..\it8dos\dist\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
for %%f in (doomgus.bat regress.bat regide.bat regall.bat pgmode.bat) do (
  copy /y %%f %TO%\ >nul
  if errorlevel 1 goto fail
)

rem ideboot: what the CompactFlash card on a sound card's IDE port needs to start the PC, from this stick's own DOS
for %%f in (ideboot.bat scsiboot.bat games2hd.bat) do (
  copy /y ..\ideboot\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
if not exist %TO%\CFBOOT md %TO%\CFBOOT
for %%f in (KERNEL.SYS COMMAND.COM) do if exist %TO%\CFBOOT\%%f attrib -r -s -h %TO%\CFBOOT\%%f
xcopy /h /y /q %TO%\COMMAND.COM %TO%\CFBOOT\ >nul
if errorlevel 1 goto fail
if exist %TO%\KERNEL.SYS xcopy /h /r /y /q %TO%\KERNEL.SYS %TO%\CFBOOT\ >nul
if not exist %TO%\KERNEL.SYS echo %TO% has no KERNEL.SYS: ideboot needs FreeDOS on the stick.
for %%f in (KERNEL.SYS COMMAND.COM) do if exist %TO%\CFBOOT\%%f attrib -r -s -h %TO%\CFBOOT\%%f
copy /y ..\ideboot\cfboot.cfg %TO%\CFBOOT\CONFIG.SYS >nul
if errorlevel 1 goto fail
copy /y ..\ideboot\cfboot.bat %TO%\CFBOOT\AUTOEXEC.BAT >nul
if errorlevel 1 goto fail

rem for games with a 16-bit DOS extender: from HX, like HDPMI32i.EXE
if exist dist\HDPMI16i.EXE copy /y dist\HDPMI16i.EXE %TO%\ >nul
if not exist %TO%\HDPMI16i.EXE echo No dist\HDPMI16i.EXE: games with a 16-bit DOS extender will not find the card.

rem not ours, so it is not here: gives the PicoGUS's CD-ROM drive its letter
if exist dist\SHSUCDX.COM copy /y dist\SHSUCDX.COM %TO%\ >nul
if not exist %TO%\SHSUCDX.COM echo No dist\SHSUCDX.COM: pgmode sb tests the CD-ROM drive without a drive letter.

set HDD=..\..\..\testbed\hdd
copy /y %HDD%\apps\pgplay\c\PGPLAY.COM %TO%\ >nul
if errorlevel 1 goto fail
if not exist %HDD%\doom\DOOM.EXE goto nodoom
xcopy /e /i /y /q %HDD%\doom %TO%\DOOM >nul
if errorlevel 1 goto fail
copy /y %HDD%\doom\DOOMGUSM.CFG %TO%\DOOM\DEFAULT.CFG >nul
if errorlevel 1 goto fail
rem for pgmode: music on the AdLib (2) or the MIDI port (8), effects on the PC speaker
powershell -NoProfile -Command "$t=Get-Content '%HDD%\doom\DOOMGUSM.CFG'; foreach ($m in @(@('DOOMADL',2),@('DOOMMID',8))) { $t -replace '^(snd_sfxdevice\s+)\d+','${1}1' -replace '^(snd_musicdevice\s+)\d+',('${1}'+$m[1]) -replace '^(snd_mport\s+)-?\d+','${1}816' | Set-Content -Encoding ASCII ('%TO%\DOOM\'+$m[0]+'.CFG') }"
if errorlevel 1 goto fail
if not exist %TO%\DOOM\DOOMMID.CFG goto fail
rem effects on a Sound Blaster, music on its AdLib part; DOOMSBG: with a GUS next to it
powershell -NoProfile -Command "$t=Get-Content '%HDD%\doom\DOOMSBM.CFG'; $t -replace '^(snd_sbdma\s+)\d+','${1}3' | Set-Content -Encoding ASCII '%TO%\DOOM\DOOMSBG.CFG'"
if errorlevel 1 goto fail
if not exist %TO%\DOOM\DOOMSBG.CFG goto fail
rem effects on that Sound Blaster, music on the GUS
powershell -NoProfile -Command "$t=Get-Content '%TO%\DOOM\DOOMSBG.CFG'; $t -replace '^(snd_musicdevice\s+)\d+','${1}5' | Set-Content -Encoding ASCII '%TO%\DOOM\DOOMTWO.CFG'"
if errorlevel 1 goto fail
if not exist %TO%\DOOM\DOOMTWO.CFG goto fail
goto duke
:nodoom
echo No Doom in %HDD%\doom. The GUS patches of the other games are there too.

:duke
set FROM=%HDD%\apps\duke3d\c\DUKE3D
if not exist %FROM%\DUKE3D.EXE (
  echo No Duke Nukem 3D in %FROM%.
  goto rott
)
xcopy /e /i /y /q %FROM% %TO%\DUKE3D >nul
if errorlevel 1 goto fail
rem sound and music on the GUS, whatever the copy on this PC is set to
powershell -NoProfile -Command "$f='%TO%\DUKE3D\DUKE3D.CFG'; (Get-Content $f) -replace '^(FXDevice|MusicDevice) = .*','$1 = 9' | Set-Content -Encoding ASCII $f"
if errorlevel 1 goto fail
findstr /b /c:"FXDevice = 9" %TO%\DUKE3D\DUKE3D.CFG >nul
if errorlevel 1 goto fail
rem for regress without a GUS: a Sound Blaster 16 with 16-bit sound over DMA 5, music on its AdLib part
copy /y %TO%\DUKE3D\DUKE3D.CFG %TO%\DUKE3D\DUKE3D.GUS >nul
powershell -NoProfile -Command "$t=Get-Content '%TO%\DUKE3D\DUKE3D.GUS'; foreach ($p in 'FXDevice=0','MusicDevice=3','NumVoices=8','NumChannels=2','NumBits=16','MixRate=11000','BlasterAddress=0x220','BlasterType=6','BlasterInterrupt=5','BlasterDma8=1','BlasterDma16=5') { $k,$v=$p -split '='; $t=$t -replace ('^(' + $k + ' = ).*'),('${1}'+$v) }; $t | Set-Content -Encoding ASCII '%TO%\DUKE3D\DUKE3D.SB'"
if errorlevel 1 goto fail
findstr /b /c:"BlasterDma16 = 5" %TO%\DUKE3D\DUKE3D.SB >nul
if errorlevel 1 goto fail

:rott
set FROM=%HDD%\apps\rott\c\ROTT
if not exist %FROM%\ROTT.EXE (
  echo No Rise of the Triad in %FROM%.
  goto config
)
xcopy /e /i /y /q %FROM% %TO%\ROTT >nul
if errorlevel 1 goto fail
if exist %FROM%\SOUND.GUS copy /y %FROM%\SOUND.GUS %TO%\ROTT\SOUND.ROT >nul
if errorlevel 1 goto fail

:config
rem FreeDOS crashes in Duke Nukem 3D without STACKS, and with small ones too
set CFG=
if exist %TO%\CONFIG.SYS set CFG=CONFIG.SYS
if exist %TO%\FDCONFIG.SYS set CFG=FDCONFIG.SYS
if defined CFG goto hascfg
>%TO%\CONFIG.SYS echo FILES=40
>>%TO%\CONFIG.SYS echo BUFFERS=20
>>%TO%\CONFIG.SYS echo STACKS=18,512
>>%TO%\CONFIG.SYS echo LASTDRIVE=Z
echo CONFIG.SYS written.
goto done
:hascfg
findstr /i "STACKS=18,512" %TO%\%CFG% >nul
if errorlevel 1 echo Please put the line STACKS=18,512 into %TO%\%CFG%: Duke Nukem 3D needs it.

:done
echo Done. Start the PC from %TO% and type: regress
echo Everything that fits the cards in the PC, with restarts in between, first after a power-off: regress all
echo With a SCSI card, first after a power-off: regress scsi
echo For Doom alone: doomgus
echo To test everything with the PC started from the IDE disk, first after a power-off: regress ide
echo For Doom played from memory: doomgus ram
echo To start the PC from a CompactFlash card on the Sound Blaster's IDE port: ideboot, from a SCSI disk: scsiboot
echo For the PicoGUS as AdLib, Tandy and CMS, MIDI or Sound Blaster, or another Sound Blaster, alone or with a GUS: pgmode
exit /b 0

:fail
echo Copying to %TO% FAILED.
exit /b 1

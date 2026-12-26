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
for %%f in (gus8888.exe gustest.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do if not exist dist\%%f (
  echo Missing: dist\%%f
  set MISSING=1
)
for %%f in (it8dos.exe fd8888.exe) do if not exist ..\it8dos\dist\%%f (
  echo Missing: ..\it8dos\dist\%%f
  set MISSING=1
)
if defined MISSING exit /b 1

for %%f in (gus8888.exe gustest.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do (
  copy /y dist\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
for %%f in (it8dos.exe fd8888.exe) do (
  copy /y ..\it8dos\dist\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
for %%f in (doomgus.bat regress.bat) do (
  copy /y %%f %TO%\ >nul
  if errorlevel 1 goto fail
)

set HDD=..\..\..\testbed\hdd
if not exist %HDD%\doom\DOOM.EXE goto nodoom
xcopy /e /i /y /q %HDD%\doom %TO%\DOOM >nul
if errorlevel 1 goto fail
copy /y %HDD%\doom\DOOMGUSM.CFG %TO%\DOOM\DEFAULT.CFG >nul
if errorlevel 1 goto fail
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
echo CONFIG.SYS written.
goto done
:hascfg
findstr /i "STACKS=18,512" %TO%\%CFG% >nul
if errorlevel 1 echo Please put the line STACKS=18,512 into %TO%\%CFG%: Duke Nukem 3D needs it.

:done
echo Done. Start the PC from %TO% and type: regress
echo For Doom alone: doomgus
exit /b 0

:fail
echo Copying to %TO% FAILED.
exit /b 1

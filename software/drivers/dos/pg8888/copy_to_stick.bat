@echo off
rem Copies pg8888, its test and the testbed's Doom and Quake to a DOS stick that starts by itself.
rem   copy_to_stick.bat E:
rem It only adds files, and writes over older copies of the programs. A Doom or Quake that is there stays.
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
for %%f in (dist\pg8888.exe dist\pgmodes.exe dist\pgmodes4.exe dist\dos4gw.exe ..\it8dos\dist\it8dos.exe pgdos.bat) do (
  if not exist %%f (
    echo Missing: %%f
    exit /b 1
  )
  copy /y %%f %TO%\ >nul
  if errorlevel 1 goto fail
)

set HDD=..\..\..\testbed\hdd
if not exist %HDD%\doom\DOOM.EXE (
  echo No Doom in %HDD%\doom.
  goto quake
)
if not exist %TO%\DOOM\DOOM.EXE xcopy /e /i /y /q %HDD%\doom %TO%\DOOM >nul
if errorlevel 1 goto fail
rem no music, effects on the PC speaker: there is no sound card on this ISA8888
powershell -NoProfile -Command "(Get-Content '%HDD%\doom\DOOMGUSM.CFG') -replace '^(snd_sfxdevice\s+)\d+','${1}1' -replace '^(snd_musicdevice\s+)\d+','${1}0' | Set-Content -Encoding ASCII '%TO%\DOOM\DOOMPG.CFG'"
if errorlevel 1 goto fail

:quake
if exist %TO%\QUAKE\QUAKE.EXE goto done
if not exist %HDD%\cd\QUAKE\QUAKE.EXE goto done
xcopy /e /i /y /q %HDD%\cd\QUAKE %TO%\QUAKE >nul
if errorlevel 1 goto fail

:done
echo Done. Start the PC from %TO% and type: pgdos
exit /b 0

:fail
echo Copying to %TO% FAILED.
exit /b 1

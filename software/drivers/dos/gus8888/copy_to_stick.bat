@echo off
rem Copies what Doom on a PicoGUS needs to a DOS stick that starts by itself (Rufus, FreeDOS).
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
for %%f in (gus8888.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do if not exist dist\%%f (
  echo Missing: dist\%%f
  set MISSING=1
)
if not exist ..\it8dos\dist\it8dos.exe (
  echo Missing: ..\it8dos\dist\it8dos.exe
  set MISSING=1
)
if defined MISSING exit /b 1

for %%f in (gus8888.exe gusload.bat HDPMI32i.EXE JEMMEX.EXE JLOAD.EXE QPIEMU.DLL) do (
  copy /y dist\%%f %TO%\ >nul
  if errorlevel 1 goto fail
)
copy /y ..\it8dos\dist\it8dos.exe %TO%\ >nul
if errorlevel 1 goto fail
copy /y doomgus.bat %TO%\ >nul
if errorlevel 1 goto fail
set DOOM=..\..\..\testbed\hdd\doom
if exist %DOOM%\DOOM.EXE (
  xcopy /e /i /y /q %DOOM% %TO%\DOOM >nul
  if errorlevel 1 goto fail
  copy /y %DOOM%\DOOMGUSM.CFG %TO%\DOOM\DEFAULT.CFG >nul
  if errorlevel 1 goto fail
) else (
  echo No Doom in %DOOM%: only the drivers were copied.
)
echo Done. Start the PC from %TO% and type: doomgus
exit /b 0

:fail
echo Copying to %TO% FAILED.
exit /b 1

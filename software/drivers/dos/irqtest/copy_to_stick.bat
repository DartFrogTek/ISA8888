@echo off
rem Copies the interrupt test to the DOS stick.
rem   copy_to_stick.bat E:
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
for %%f in (dist\irqtest.exe irqgo.bat ..\it8dos\dist\it8dos.exe) do (
  copy /y %%f %TO%\ >nul
  if errorlevel 1 (
    echo Copying %%f to %TO% FAILED.
    exit /b 1
  )
)
echo Done. Start the PC from %TO% and type: irqgo

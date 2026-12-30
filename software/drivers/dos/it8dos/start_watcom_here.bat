@echo off
rem The Open Watcom environment for the build_watcom.bat files.  Which folder: the one that build.ps1
rem asked for and keeps in build\watcom-path.txt, else C:\WATCOM, else tools\watcom of this repository.
rem Exit code 1: none of them has it.
set OW=
if exist "%~dp0build\watcom-path.txt" set /p OW=<"%~dp0build\watcom-path.txt"
if defined OW if not exist "%OW%\h\stdio.h" set OW=
if not defined OW if exist C:\WATCOM\H\stdio.h set OW=C:\WATCOM
if not defined OW if exist "%~dp0..\..\..\..\tools\watcom\h\stdio.h" for %%d in ("%~dp0..\..\..\..\tools\watcom") do set OW=%%~fd
if not defined OW (
  echo Open Watcom was not found. Run it8dos\build.ps1 once: it asks for the folder, or downloads it.
  exit /b 1
)
echo Open Watcom: %OW%
set WATCOM=%OW%
set PATH=%OW%\BINNT;%OW%\BINW;%PATH%
if exist "%OW%\BINNT64\wcl.exe" set PATH=%OW%\BINNT64;%PATH%
set INCLUDE=%OW%\H
set EDPATH=%OW%\EDDAT
set OW=
cd /d "%~dp0"
exit /b 0

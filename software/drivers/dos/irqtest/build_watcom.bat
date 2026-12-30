@echo off
rem irqtest.exe with Open Watcom, real-mode DOS
setlocal
if "%WATCOM%"=="" call "%~dp0..\it8dos\start_watcom_here.bat"
cd /d "%~dp0"
if "%WATCOM%"=="" exit /b 1
if not exist dist mkdir dist
if not exist build mkdir build
wcl -q -ml -3 -s -wx -bt=dos -lr -k4096 -fo=build\irqtest.obj -fe=dist\irqtest.exe irqtest.c
if errorlevel 1 exit /b 1
echo Build OK: dist\irqtest.exe

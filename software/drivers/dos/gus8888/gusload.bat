@echo off
rem A GUS on the ISA8888 for games on real DOS: loads all that gus8888 needs.
rem Run it once after each start of the PC, then start the game.
rem gusload /p loads gus8888 without the card's real interrupt.
rem Next to it: it8dos.exe gus8888.exe jemmex.exe jload.exe qpiemu.dll hdpmi32i.exe
set ULTRASND=240,1,1,5,5
if "%ULTRADIR%"=="" if exist c:\doom\ultrasnd\nul set ULTRADIR=C:\DOOM\ULTRASND
if "%ULTRADIR%"=="" set ULTRADIR=C:\ULTRASND
gus8888 /s >nul
if not errorlevel 1 goto loaded
it8dos setup
if errorlevel 1 goto fail
rem jemmex and qpiemu are for real-mode games, hdpmi32i is for the others
jemmex load
jload qpiemu.dll
hdpmi32i -r -x
if "%1"=="" gus8888
if not "%1"=="" gus8888 %1
if errorlevel 1 goto fail
goto end
:loaded
echo gus8888 is loaded already.
goto end
:fail
echo gusload: stopped, see the message above.
:end

@echo off
rem A GUS, a Sound Blaster, or a PicoGUS in another mode, on the ISA8888 for games on real DOS:
rem loads all that gus8888 needs.
rem Run it once after each start of the PC, then start the game.
rem gusload /p loads gus8888 without the card's real interrupt, gusload /joy with
rem the PicoGUS's joystick port, gusload /sb for the Sound Blaster next to a GUS,
rem gusload /dma16 for a Sound Blaster 16 whose 16-bit sound goes over DMA 5,
rem gusload /both for a GUS and a Sound Blaster in the same game (DMA 1 and DMA 3).
rem gusload /16, alone or before one of those, also for games with a 16-bit DOS extender.
rem Next to it: it8dos.exe gus8888.exe jemmex.exe jload.exe qpiemu.dll hdpmi32i.exe,
rem and for /16 also gus16.exe hdpmi16i.exe
set X16=
if "%1"=="/16" set X16=1
if "%1"=="/16" shift
set ULTRASND=240,1,1,5,5
rem two cards: IRQ 5 is the Sound Blaster's
if "%1"=="/both" set ULTRASND=240,1,1,3,3
if "%ULTRADIR%"=="" if exist c:\doom\ultrasnd\nul set ULTRADIR=C:\DOOM\ULTRASND
if "%ULTRADIR%"=="" set ULTRADIR=C:\ULTRASND
gus8888 /s >nul
if not errorlevel 1 goto loaded
it8dos setup
if errorlevel 1 goto fail
rem jemmex and qpiemu are for real-mode games, hdpmi32i is for the others
jemmex load
jload qpiemu.dll
rem memory below 16 MB for the card, before the next programs take it
it8dos dma
rem the 16-bit one first: the last one is asked first, and only hdpmi32i knows both kinds
if not "%X16%"=="" hdpmi16i -r -x4
hdpmi32i -r -x
gus8888 %1 %2
if errorlevel 1 goto fail
if not "%X16%"=="" gus16
rem a Sound Blaster: games look for BLASTER
gus8888 /set > setsnd.bat
if not errorlevel 2 goto end
if errorlevel 3 goto end
call setsnd
goto end
:loaded
echo gus8888 is loaded already.
if not "%X16%"=="" echo For /16 restart the PC and begin with that.
goto end
:fail
echo gusload: stopped, see the message above.
:end

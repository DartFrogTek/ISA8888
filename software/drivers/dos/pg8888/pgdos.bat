@echo off
rem The PicoGFX as a second monitor on real DOS: sets up the card, loads pg8888,
rem shows a picture in each video mode, then starts Doom without a sound card.
rem The report is PGDOS.TXT.  pgdos nogame leaves Doom out.
echo pgdos >pgdos.txt
pg8888 /s >nul
if not errorlevel 1 goto loaded
it8dos setup
if errorlevel 1 goto fail
pg8888 >>pgdos.txt
if errorlevel 1 goto fail
:loaded
pgmodes >>pgdos.txt
pgmodes4 >>pgdos.txt
pg8888 /s >>pgdos.txt
if "%1"=="nogame" goto end
if not exist doom\doompg.cfg goto end
cd doom
doom -config doompg.cfg
cd ..
echo Doom >>pgdos.txt
pg8888 /s >>pgdos.txt
goto end
:fail
type pgdos.txt
echo pgdos: stopped, see the message above.
goto quit
:end
type pgdos.txt
:quit

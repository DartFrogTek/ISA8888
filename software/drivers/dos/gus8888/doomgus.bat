@echo off
rem Doom with a PicoGUS on the ISA8888, on real DOS. The counts go to GUS.TXT.
cd \
set ULTRADIR=C:\DOOM\ULTRASND
call gusload
gus8888 /s >nul
if errorlevel 1 goto end
cd \doom
doom %1 %2 %3 %4
cd \
gus8888 /s > gus.txt
type gus.txt
:end

@echo off
rem Doom with a PicoGUS on the ISA8888, on real DOS. The counts go to GUS.TXT.
rem   doomgus        from the disk
rem   doomgus ram    copied to memory first: no disk is read while it plays.
rem                  Settings and saved games are copied back when Doom ends.
cd \
set ULTRADIR=C:\DOOM\ULTRASND
call gusload
gus8888 /s >nul
if errorlevel 1 goto end
if "%1"=="ram" goto ram
if "%1"=="RAM" goto ram
cd \doom
doom %1 %2 %3 %4
cd \
gus8888 /s > gus.txt
type gus.txt
goto end

:ram
set RD=
rd8888
if errorlevel 1 goto end
rd8888 /set > setrd.bat
call setrd
del setrd.bat
if "%RD%"=="" goto end
if exist %RD%\doom\ready.txt goto play
echo Copying Doom to memory ...
if not exist %RD%\doom\nul md %RD%\doom
if not exist %RD%\doom\ultrasnd\nul md %RD%\doom\ultrasnd
if not exist %RD%\doom\ultrasnd\midi\nul md %RD%\doom\ultrasnd\midi
for %%f in (exe wad dsg) do if exist c:\doom\*.%%f copy /y c:\doom\*.%%f %RD%\doom > nul
if exist c:\doom\ultrasnd\*.ini copy /y c:\doom\ultrasnd\*.ini %RD%\doom\ultrasnd > nul
copy /y c:\doom\ultrasnd\midi\*.* %RD%\doom\ultrasnd\midi > nul
rem did everything fit?
set FULL=
cd \doom
for %%f in (*.exe *.wad *.dsg) do if not exist %RD%\doom\%%f set FULL=1
if exist ultrasnd\midi\nul cd ultrasnd\midi
for %%f in (*.pat) do if not exist %RD%\doom\ultrasnd\midi\%%f set FULL=1
cd \
if "%FULL%"=="1" goto full
echo ready > %RD%\doom\ready.txt
:play
copy /y c:\doom\*.cfg %RD%\doom > nul
set ULTRADIR=%RD%\DOOM\ULTRASND
rem regress all: keys for a run without anybody
if not "%GKEYS%"=="" gus8888 /g=%GKEYS%
%RD%
cd \doom
doom %2 %3 %4 %5 %6 %7 %8
c:
cd \
set ULTRADIR=C:\DOOM\ULTRASND
copy /y %RD%\doom\*.cfg c:\doom > nul
if exist %RD%\doom\*.dsg copy /y %RD%\doom\*.dsg c:\doom > nul
gus8888 /s > gus.txt
type gus.txt
echo Doom stays in memory until the restart, or rd8888 /u.
goto end
:full
echo Doom did not fit into memory. doomgus plays it from the disk.
rd8888 /u
set FULL=
:end

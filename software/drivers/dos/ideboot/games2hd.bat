@echo off
rem Copies the games of this stick to the disk %1 (D:), each only if it is not there yet.
rem ideboot test uses it, so that regress ide can play them from the disk.
if not exist c:\doom\doom.exe goto duke
if exist %1\doom\copying.txt goto doom
if exist %1\doom\doom.exe goto doomcfg
:doom
echo Copying Doom to %1 ...
if not exist %1\doom\nul md %1\doom
if not exist %1\doom\ultrasnd\nul md %1\doom\ultrasnd
if not exist %1\doom\ultrasnd\midi\nul md %1\doom\ultrasnd\midi
echo not complete > %1\doom\copying.txt
copy /y c:\doom\*.* %1\doom > nul
if errorlevel 1 goto duke
if exist c:\doom\ultrasnd\*.ini copy /y c:\doom\ultrasnd\*.ini %1\doom\ultrasnd > nul
if exist c:\doom\ultrasnd\midi\*.* copy /y c:\doom\ultrasnd\midi\*.* %1\doom\ultrasnd\midi > nul
if errorlevel 1 goto duke
del %1\doom\copying.txt
:doomcfg
for %%f in (doomsbm doomsbg doomtwo) do if exist c:\doom\%%f.cfg if not exist %1\doom\%%f.cfg copy c:\doom\%%f.cfg %1\doom > nul
:duke
if not exist c:\duke3d\duke3d.exe goto rott
if exist %1\duke3d\copying.txt goto duke2
if exist %1\duke3d\duke3d.exe goto rott
:duke2
echo Copying Duke Nukem 3D to %1 ...
if not exist %1\duke3d\nul md %1\duke3d
echo not complete > %1\duke3d\copying.txt
copy /y c:\duke3d\*.* %1\duke3d > nul
if errorlevel 1 goto rott
del %1\duke3d\copying.txt
:rott
if not exist c:\rott\rott.exe goto end
if exist %1\rott\copying.txt goto rott2
if exist %1\rott\rott.exe goto end
:rott2
echo Copying Rise of the Triad to %1 ...
if not exist %1\rott\nul md %1\rott
echo not complete > %1\rott\copying.txt
copy /y c:\rott\*.* %1\rott > nul
if errorlevel 1 goto end
del %1\rott\copying.txt
:end

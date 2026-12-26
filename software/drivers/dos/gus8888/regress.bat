@echo off
rem Every card on the ISA8888, on real DOS: each alone, all at once, then the
rem games.  The report is REGRESS.TXT, the details are IT8DOS.LOG.
rem   regress [sha=839D351F1C97]     the start of the disk's SHA-256, if known
rem A DOS disk with some files must be in A:.  Nothing is written to it.
c:
cd \
set PATH=C:\
set BAD=
set ULTRADIR=C:\DOOM\ULTRASND
gus8888 /s >nul
if not errorlevel 1 goto again
if exist regress.old del regress.old
if exist regress.txt ren regress.txt regress.old
echo ISA8888 regression on DOS > regress.txt
date /t >> regress.txt
time /t >> regress.txt
ver >> regress.txt

echo .... cards: started >> regress.txt
it8dos test sum=regress.txt %1 %2
if errorlevel 6 goto dead
if errorlevel 1 set BAD=1

echo .... floppy as A: started >> regress.txt
fd8888
if errorlevel 1 goto nofd
if not exist flop\nul md flop
copy /y a:*.* flop
fd8888 /s > fd.txt
if errorlevel 1 goto badfd
echo PASS  floppy as A:             files copied, no failed call >> regress.txt
goto fdend
:badfd
echo FAIL  floppy as A:             see the end of this file >> regress.txt
set BAD=1
:fdend
fd8888 /u
if errorlevel 1 goto nofd
goto gus
:nofd
echo FAIL  floppy as A:             fd8888 did not load or unload >> regress.txt
set BAD=1

:gus
echo .... GUS for DOS programs: started >> regress.txt
call gusload
gus8888 /s >nul
if errorlevel 1 goto nogus
gustest >> regress.txt
if errorlevel 1 set BAD=1

if not exist doom\doom.exe goto nodoom
echo .... Doom: started >> regress.txt
gus8888 /g=5,50,44,15
cd \doom
doom -skill 1 -warp 1 1
cd \
gus8888 /c=Doom >> regress.txt
if errorlevel 1 set BAD=1
goto duke
:nodoom
echo SKIP  Doom                     not on this stick >> regress.txt
:duke
if not exist duke3d\duke3d.exe goto noduke
echo .... Duke Nukem 3D: started >> regress.txt
gus8888 /g=5,60,44,15
cd \duke3d
duke3d /v1 /l1 /s1
cd \
gus8888 /c=Duke Nukem 3D >> regress.txt
if errorlevel 1 set BAD=1
goto rott
:noduke
echo SKIP  Duke Nukem 3D            not on this stick >> regress.txt
:rott
if not exist rott\rott.exe goto norott
echo .... Rise of the Triad: started >> regress.txt
gus8888 /g=26,80,44,15+31,1C,1C,1C-02
cd \rott
rott nowait
cd \
gus8888 /c=Rise of the Triad >> regress.txt
if errorlevel 1 set BAD=1
goto sum
:norott
echo SKIP  Rise of the Triad        not on this stick >> regress.txt
goto sum

:nogus
echo FAIL  GUS for DOS programs     gus8888 did not load >> regress.txt
set BAD=1
:sum
if "%BAD%"=="" echo RESULT: PASS >> regress.txt
if not "%BAD%"=="" echo RESULT: FAIL >> regress.txt
echo --- fd8888 >> regress.txt
if exist fd.txt type fd.txt >> regress.txt
echo --- gus8888 >> regress.txt
gus8888 /s >> regress.txt
cls
type regress.txt
echo Finished. Bring back REGRESS.TXT and IT8DOS.LOG.
goto end
:dead
echo RESULT: FAIL, card access stopped. Power off at the wall for 30 seconds. >> regress.txt
type regress.txt
goto end
:again
echo gus8888 is loaded already. Restart the PC, then run regress first.
:end

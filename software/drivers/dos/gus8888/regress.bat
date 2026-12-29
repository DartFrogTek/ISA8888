@echo off
rem Every card on the ISA8888, on real DOS: each alone, all at once, then the
rem games.  The report is REGRESS.TXT, the details are IT8DOS.LOG.
rem   regress [sha=839D351F1C97]     the start of the disk's SHA-256, if known
rem   regress nonet                  no network cable, or no DHCP on the network
rem What needs a network card is left out if none answers, and so is the SCSI disk
rem without a second ISA8888.  hdtest writes to that disk, in a directory of its own.
rem A DOS disk with some files must be in A:.  Nothing is written to it.
c:
cd \
set PATH=C:\
set BAD=
set NET=1
if "%1"=="nonet" set NET=
if "%1"=="nonet" shift
set ULTRADIR=C:\DOOM\ULTRASND
gus8888 /s >nul
if not errorlevel 1 goto again
if exist regress.old del regress.old
if exist fd2.txt del fd2.txt
if exist ne.txt del ne.txt
if exist ne2.txt del ne2.txt
if exist hd.txt del hd.txt
set HD=
if exist regress.txt ren regress.txt regress.old
echo ISA8888 regression on DOS > regress.txt
date /t >> regress.txt
time /t >> regress.txt
ver >> regress.txt

echo .... cards: started >> regress.txt
it8dos test sum=regress.txt %1 %2
if errorlevel 6 goto dead
if errorlevel 5 goto v86
if errorlevel 1 set BAD=1

if "%NET%"=="" goto nonet
echo .... network card: started >> regress.txt
ne8888
if errorlevel 1 goto noned
nettest > net.txt
if not errorlevel 1 goto netok
set BAD=1
set NET=
:netok
type net.txt >> regress.txt
ne8888 /s > ne.txt
ne8888 /u
if not errorlevel 1 goto netend
echo FAIL  network card             ne8888 did not unload >> regress.txt
set BAD=1
set NET=
goto netend
:noned
echo SKIP  network card             no NE2000, or ne8888 did not load >> regress.txt
set NET=
goto netend
:nonet
echo SKIP  network card             nonet >> regress.txt
:netend

echo .... SCSI disk: started >> regress.txt
it8dos -c 2 setup scsi
if errorlevel 6 goto badhd
if errorlevel 1 goto nohd
hd8888
if errorlevel 1 goto nohd
hd8888 /set > sethd.bat
call sethd
hdtest %HD% >> regress.txt
if not errorlevel 1 goto hdend
set BAD=1
goto hdend
:badhd
echo FAIL  SCSI disk                the second ISA8888 was not set up: see IT8DOS.LOG >> regress.txt
set BAD=1
goto hdend
:nohd
echo SKIP  SCSI disk                no second ISA8888, or no SCSI disk on it >> regress.txt
:hdend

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
set X2=
if exist hdpmi16i.exe set X2=/16
call gusload %X2% /joy
gus8888 /s >nul
if errorlevel 1 goto nogus
gus8888 /set >nul
if errorlevel 2 goto notgus
gustest >> regress.txt
if errorlevel 1 set BAD=1
if "%X2%"=="" goto no16
echo .... GUS for 16-bit DOS extenders: started >> regress.txt
gustest2 >> regress.txt
if errorlevel 1 set BAD=1
goto end16
:no16
echo SKIP  16-bit prot. GUS test    no HDPMI16I.EXE on this stick >> regress.txt
:end16
set X2=

rem the PicoGUS's MIDI and joystick ports, next to its GUS.  Its other modes: pgmode
echo .... MIDI and joystick: started >> regress.txt
set DOS4G=quiet
pgtest >> regress.txt
if errorlevel 5 set BAD=1
pgtest4 >> regress.txt
if errorlevel 5 set BAD=1
set DOS4G=

echo .... GUS and floppy in one program: started >> regress.txt
fd8888
if errorlevel 1 goto nofd2
gusflop >> regress.txt
if errorlevel 1 set BAD=1
set DOS4G=quiet
gusflop4 >> regress.txt
if errorlevel 1 set BAD=1
if "%HD%"=="" goto nohd2
echo .... GUS, floppy and SCSI disk in one program: started >> regress.txt
gusflop %HD% >> regress.txt
if errorlevel 1 set BAD=1
gusflop4 %HD% >> regress.txt
if errorlevel 1 set BAD=1
:nohd2
set DOS4G=
if "%NET%"=="" goto nonet2
echo .... GUS, floppy and network in one program: started >> regress.txt
ne8888
if errorlevel 1 goto noned2
gusflop net %HD% >> regress.txt
if errorlevel 1 set BAD=1
ne8888 /s > ne2.txt
ne8888 /u
if not errorlevel 1 goto nonet2
:noned2
echo FAIL  GUS, floppy and network  ne8888 did not load or unload next to the other two >> regress.txt
set BAD=1
:nonet2
fd8888 /s > fd2.txt
fd8888 /u
if not errorlevel 1 goto both
echo FAIL  GUS and floppy          fd8888 did not unload >> regress.txt
set BAD=1
goto both
:nofd2
echo FAIL  GUS and floppy          fd8888 did not load next to gus8888 >> regress.txt
set BAD=1
:both
if "%HD%"=="" goto hdout
hd8888 /s > hd.txt
if errorlevel 1 set BAD=1
hd8888 /u
if not errorlevel 1 goto hdout
echo FAIL  SCSI disk                hd8888 did not unload >> regress.txt
set BAD=1
:hdout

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

:notgus
echo SKIP  GUS for DOS programs     no card in GUS mode. For this one: restart, then pgmode >> regress.txt
goto sum
:nogus
echo FAIL  GUS for DOS programs     gus8888 did not load, it says: >> regress.txt
set BAD=1
rem once more, for the reason
gus8888 /joy >> regress.txt
:sum
if "%BAD%"=="" echo RESULT: PASS >> regress.txt
if not "%BAD%"=="" echo RESULT: FAIL >> regress.txt
echo --- fd8888 >> regress.txt
if exist fd.txt type fd.txt >> regress.txt
if exist fd2.txt echo --- fd8888 with gus8888 >> regress.txt
if exist fd2.txt type fd2.txt >> regress.txt
if exist ne.txt echo --- ne8888 >> regress.txt
if exist ne.txt type ne.txt >> regress.txt
if exist ne2.txt echo --- ne8888 with the other two >> regress.txt
if exist ne2.txt type ne2.txt >> regress.txt
if exist hd.txt echo --- hd8888 >> regress.txt
if exist hd.txt type hd.txt >> regress.txt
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
:v86
echo RESULT: not run, JEMMEX is loaded already. Restart the PC first. >> regress.txt
:again
echo gus8888 or JEMMEX is loaded already. Restart the PC, then run regress first.
:end

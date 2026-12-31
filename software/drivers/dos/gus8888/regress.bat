@echo off
rem Every card on the ISA8888, on real DOS: each alone, all at once, then the
rem games.  The report is REGRESS.TXT, the details are IT8DOS.LOG.
rem   regress [sha=839D351F1C97]     the start of the disk's SHA-256, if known
rem   regress nonet                  no network cable, or no DHCP on the network
rem   regress scsi                   with a SCSI card (UMAX UDS-IS11) next to the others.
rem                                  First of all after the power was off for 30 seconds.
rem                                  Its port is 280h then, so a GUS and its MIDI port can be there too
rem   regress ide                    starts the PC from the disk on a Sound Blaster's IDE port and
rem                                  tests everything from there (regide.bat, REGIDE.TXT)
rem   regress all                    looks which cards are there and runs everything that fits them,
rem                                  with restarts of the PC in between (regall.bat, REGALL.TXT)
rem What needs a network card is left out if none answers, and so is the SCSI disk
rem without "scsi" or a second ISA8888.  hdtest writes to that disk, in a directory of its own.
rem Without a GUS the Sound Blaster is tested in its place, a Sound Blaster 16 with "scsi"
rem also over DMA 5.
rem A DOS disk with some files must be in A:.  Nothing is written to it.
c:
cd \
set PATH=C:\
if "%1"=="ide" goto ide
if "%1"=="all" goto all
set BAD=
set NET=1
set SC=
if "%1"=="scsi" set SC=1
if "%1"=="scsi" shift
if "%1"=="nonet" set NET=
if "%1"=="nonet" shift
if "%1"=="scsi" set SC=1
if "%1"=="scsi" shift
set ULTRADIR=C:\DOOM\ULTRASND
gus8888 /s >nul
if not errorlevel 1 goto again
if exist regress.old del regress.old
if exist fd2.txt del fd2.txt
if exist ne.txt del ne.txt
if exist ne2.txt del ne2.txt
if exist hd.txt del hd.txt
if exist regcards.bat del regcards.bat
set HD=
if exist regress.txt ren regress.txt regress.old
echo ISA8888 regression on DOS > regress.txt
date /t >> regress.txt
time /t >> regress.txt
ver >> regress.txt

if "%SC%"=="" goto cards
echo .... setup with a SCSI card: started >> regress.txt
it8dos setup scsi
if errorlevel 1 goto noscsi
:cards
echo .... cards: started >> regress.txt
it8dos test sum=regress.txt list=regcards.bat %1 %2
if errorlevel 6 goto dead
rem 5 = a test failed: the other cards are tested all the same.  4 = JEMMEX or EMM386
if errorlevel 5 goto cardbad
if errorlevel 4 goto v86
if not errorlevel 1 goto cardend
:cardbad
set BAD=1
:cardend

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
if not "%SC%"=="" goto hdload
it8dos -c 2 setup scsi
if errorlevel 6 goto badhd
if errorlevel 1 goto nohd
:hdload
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
if "%SC%"=="" goto skiphd
echo FAIL  SCSI disk                hd8888 did not load, it says: >> regress.txt
hd8888 >> regress.txt
set BAD=1
goto hdend
:skiphd
echo SKIP  SCSI disk                not asked for (regress scsi), and no second ISA8888 with one >> regress.txt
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
rem with a SCSI card and no GUS: a Sound Blaster 16 also over DMA 5
set KIND=/joy
if "%SC%"=="" goto kind
set GUS=1
if exist regcards.bat call regcards
if "%GUS%"=="" set KIND=/dma16
if not "%GUS%"=="" set KIND=
for %%v in (FDC NE2K GUS PGUS SB SBPNP) do set %%v=
:kind
call gusload %X2% %KIND%
set KIND=
gus8888 /s >nul
if errorlevel 1 goto nogus
gus8888 /set >nul
if errorlevel 3 goto notgus
if errorlevel 2 goto sbcard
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
set SNDCFG=
goto hdbye

:sbcard
echo .... Sound Blaster for DOS programs: started >> regress.txt
set DOS4G=quiet
sbtest >> regress.txt
if errorlevel 1 set BAD=1
sbtest4 >> regress.txt
if errorlevel 1 set BAD=1
if "%X2%"=="" goto sbno16
sbtest2 >> regress.txt
if errorlevel 1 set BAD=1
:sbno16
set X2=
echo .... Sound Blaster next to the others in one program: started >> regress.txt
set FL=flop
fd8888
if not errorlevel 1 goto sbfd
echo FAIL  Sound Blaster and floppy    fd8888 did not load next to gus8888 >> regress.txt
set BAD=1
set FL=
:sbfd
sbtest4 %FL% %HD% >> regress.txt
if errorlevel 1 set BAD=1
if "%NET%"=="" goto sball
ne8888
if not errorlevel 1 goto sball
echo FAIL  Sound Blaster and network   ne8888 did not load next to gus8888 >> regress.txt
set BAD=1
set NET=
:sball
if not "%NET%"=="" set NET=net
sbtest %FL% %NET% %HD% >> regress.txt
if errorlevel 1 set BAD=1
set DOS4G=
if "%NET%"=="" goto sbnet
ne8888 /s > ne2.txt
ne8888 /u
:sbnet
if "%FL%"=="" goto sbfdu
fd8888 /s > fd2.txt
fd8888 /u
:sbfdu
set FL=
set SNDCFG=1

:hdbye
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
set CFG=default.cfg
if "%SNDCFG%"=="1" set CFG=doomsbm.cfg
gus8888 /g=5,50,44,15
cd \doom
doom -config %CFG% -skill 1 -warp 1 1
cd \
set CFG=
gus8888 /c=Doom >> regress.txt
if errorlevel 1 set BAD=1
goto duke
:nodoom
echo SKIP  Doom                     not on this stick >> regress.txt
:duke
if not exist duke3d\duke3d.exe goto noduke
echo .... Duke Nukem 3D: started >> regress.txt
cd \duke3d
if not exist duke3d.gus goto dukego
if "%SNDCFG%"=="" copy /y duke3d.gus duke3d.cfg
if "%SNDCFG%"=="1" copy /y duke3d.sb duke3d.cfg
:dukego
gus8888 /g=5,60,44,15
duke3d /v1 /l1 /s1
if exist duke3d.gus copy /y duke3d.gus duke3d.cfg
cd \
gus8888 /c=Duke Nukem 3D >> regress.txt
if errorlevel 1 set BAD=1
goto rott
:noduke
echo SKIP  Duke Nukem 3D            not on this stick >> regress.txt
:rott
if not exist rott\rott.exe goto norott
if "%SNDCFG%"=="1" goto rottgus
echo .... Rise of the Triad: started >> regress.txt
gus8888 /g=26,80,44,15+31,1C,1C,1C-02
cd \rott
rott nowait
cd \
gus8888 /c=Rise of the Triad >> regress.txt
if errorlevel 1 set BAD=1
goto sum
:rottgus
echo SKIP  Rise of the Triad        set up for a GUS on this stick >> regress.txt
goto sum
:norott
echo SKIP  Rise of the Triad        not on this stick >> regress.txt
goto sum

:notgus
echo SKIP  GUS for DOS programs     no card in GUS or Sound Blaster mode. For this one: restart, then pgmode >> regress.txt
goto sum
:nogus
echo FAIL  GUS for DOS programs     gus8888 did not load, it says: >> regress.txt
set BAD=1
rem once more, for the reason
gus8888 /joy >> regress.txt
:sum
set SNDCFG=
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
:noscsi
echo RESULT: not run, no setup for a SCSI card: see IT8DOS.LOG. It must be the first after a power-off. >> regress.txt
echo Power off at the wall for 30 seconds, then: regress scsi
type regress.txt
goto end
:ide
regide ide %2 %3
:all
regall %2 %3 %4
:v86
echo RESULT: not run, JEMMEX is loaded already. Restart the PC first. >> regress.txt
:again
echo gus8888 or JEMMEX is loaded already. Restart the PC, then run regress first.
:end

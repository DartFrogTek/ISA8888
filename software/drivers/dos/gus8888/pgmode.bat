@echo off
rem A PicoGUS on the ISA8888 in another mode, or a Sound Blaster, on real DOS:
rem switches it, loads gus8888 for it, tests what it has and plays it.  The report is PGMODE.TXT.
rem   pgmode adlib       AdLib, and Doom with its music on it if Doom is there
rem   pgmode psg         Tandy 3-voice and CMS / Game Blaster
rem   pgmode midi        MIDI (needs a synthesizer), and Doom too
rem   pgmode gus         back to GUS
rem   pgmode sb          Sound Blaster: tones, then the CD-ROM drive (a disc image on the
rem                      card's USB stick), then with the floppy (a disk with files in
rem                      A:) and the network, then Doom
rem   pgmode sbcard      the same on a Sound Blaster card of its own (without the CD-ROM drive)
rem   pgmode sb16        the same, and a Sound Blaster 16's 16-bit sound over DMA 5 (CT2230, 16-bit slot)
rem   pgmode both        that card and a GUS at the same time: the card on DMA 3, the
rem                      PicoGUS on DMA 1.  Doom's music is on the GUS then
rem Once after each start of the PC: gus8888 stays.  Then start a game of yours.
c:
cd \
set PATH=C:\
set NEED=
if "%1"=="adlib" set NEED=amj
if "%1"=="psg" set NEED=cmj
if "%1"=="midi" set NEED=mj
if "%1"=="gus" set NEED=mj
if "%1"=="sb" set NEED=amj
if "%1"=="sbcard" set NEED=a
if "%1"=="sb16" set NEED=a
if "%1"=="both" set NEED=a
set TWO=
set X2=
if exist hdpmi16i.exe set X2=/16
if "%NEED%"=="" goto usage
gus8888 /s >nul
if not errorlevel 1 goto again
echo ---- pgmode %1 >> pgmode.txt
date /t >> pgmode.txt
time /t >> pgmode.txt
if "%1"=="sb16" goto sb16
if not "%1"=="sbcard" goto switch
call gusload %X2% /sb
goto isit
:sb16
call gusload %X2% /dma16
goto isit
:switch
echo .... switching: started >> pgmode.txt
if "%1"=="both" it8dos mode gus
if not "%1"=="both" it8dos mode %1
if errorlevel 4 goto fail
if errorlevel 3 goto off
if errorlevel 1 goto fail
if "%1"=="both" goto two
echo PASS  PicoGUS in %1 mode >> pgmode.txt
call gusload %X2% /joy
goto isit
:two
echo PASS  PicoGUS in GUS mode >> pgmode.txt
set TWO=gus
call gusload %X2% /both
:isit
gus8888 /s >nul
if errorlevel 1 goto nogus
echo .... its parts: started >> pgmode.txt
set DOS4G=quiet
pgtest %NEED% >> pgmode.txt
pgtest4 %NEED% >> pgmode.txt
set DOS4G=
type pgmode.txt
echo Listen: C E G C from each part, and four chords from the MIDI port.
if "%1"=="adlib" pgplay A
if "%1"=="psg" pgplay TC
if "%1"=="midi" pgplay M
gus8888 /set >nul
if errorlevel 3 goto notsb
if errorlevel 2 goto sb
:notsb
if not "%1"=="gus" pgplay I >> pgmode.txt
if "%1"=="adlib" set CFG=DOOMADL.CFG
if "%1"=="midi" set CFG=DOOMMID.CFG
goto doom

:sb
echo Now tones on the Sound Blaster, then with the floppy: they stop while it reads.
echo .... Sound Blaster: started >> pgmode.txt
set DOS4G=quiet
sbtest %TWO% >> pgmode.txt
sbtest4 %TWO% >> pgmode.txt
if not "%X2%"=="" sbtest2 >> pgmode.txt
if not "%1"=="sb" goto sbflop
echo Now the CD-ROM drive: up to 16 MB of the disc twice, then its music.
echo .... CD-ROM drive: started >> pgmode.txt
cd8888
if errorlevel 1 goto sbnocd
cdtest dev >> pgmode.txt
if not exist shsucdx.com goto sbcdend
echo .... CD-ROM drive letter: started >> pgmode.txt
shsucdx /D:CD8888
cdtest quiet >> pgmode.txt
shsucdx /U
:sbcdend
cd8888 /s >> pgmode.txt
cd8888 /u
goto sbflop
:sbnocd
echo SKIP  CD-ROM drive             cd8888 did not load >> pgmode.txt
:sbflop
fd8888
if errorlevel 1 goto sbnofd
echo .... Sound Blaster and floppy: started >> pgmode.txt
sbtest4 flop %TWO% >> pgmode.txt
set NETW=
ne8888
if not errorlevel 1 set NETW=net
if "%NETW%"=="net" echo .... Sound Blaster, floppy and network: started >> pgmode.txt
sbtest flop %NETW% %TWO% >> pgmode.txt
if "%NETW%"=="net" ne8888 /s >> pgmode.txt
if "%NETW%"=="net" ne8888 /u
set NETW=
fd8888 /s >> pgmode.txt
fd8888 /u
goto sbdoom
:sbnofd
echo SKIP  Sound Blaster and floppy    no floppy controller, or fd8888 did not load >> pgmode.txt
:sbdoom
set DOS4G=
set CFG=DOOMSBM.CFG
if "%BLASTER%"=="A220 I5 D3 H3 T6" set CFG=DOOMSBG.CFG
if "%TWO%"=="gus" set CFG=DOOMTWO.CFG

:doom
if "%CFG%"=="" goto done
if not exist doom\doom.exe goto done
if not exist doom\%CFG% goto done
echo .... Doom: started >> pgmode.txt
gus8888 /g=5,50,44,15
cd \doom
doom -config %CFG% -skill 1 -warp 1 1
cd \
gus8888 /c=Doom on %1 >> pgmode.txt
:done
set CFG=
echo RESULT: done >> pgmode.txt
gus8888 /s >> pgmode.txt
cls
type pgmode.txt
echo The report is PGMODE.TXT. For another mode restart the PC and run pgmode again.
goto end
:off
echo The mode is saved. Power off at the wall for 30 seconds, then the same command again.
echo WAIT  the mode for %1 is saved, power off for it >> pgmode.txt
goto end
:nogus
rem once more, for the reason
echo FAIL  gus8888 did not load, it says: >> pgmode.txt
set OPT=/joy
if "%1"=="sbcard" set OPT=/sb
if "%1"=="sb16" set OPT=/dma16
if "%1"=="both" set OPT=/both
gus8888 %OPT% >> pgmode.txt
set OPT=
type pgmode.txt
goto end
:fail
echo FAIL  see the message on the screen and IT8DOS.LOG >> pgmode.txt
echo pgmode: stopped, see the message above.
goto end
:again
echo gus8888 is loaded already. Restart the PC, then run pgmode first.
goto end
:usage
echo pgmode adlib, pgmode psg, pgmode midi, pgmode gus, pgmode sb, pgmode sbcard, pgmode sb16 or pgmode both
:end
set NEED=
set TWO=

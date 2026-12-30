@echo off
rem The extended regression: looks which cards are there, makes a plan of every test that fits
rem them, and runs one part after the other, with a restart of the PC in between.  It goes on by
rem itself: a line at the end of the stick's AUTOEXEC.BAT does that until the run is over.
rem   regress all            this
rem   regress all nonet      no network cable, or no DHCP on the network
rem   regress all quick      without the PicoGUS's other modes and Doom from memory
rem   regress all noscsi     no SCSI card, and its port stays closed
rem   regall go              goes on, if it was stopped with Esc
rem   regall stop            ends the run
rem First of all after the power was off for 30 seconds.  A DOS disk with some files must be in
rem A:.  The stick must be the first thing the PC starts from.  The report is REGALL.TXT.
c:
cd \
set PATH=C:\
if "%1"=="stop" goto stop
gus8888 /s >nul
if not errorlevel 1 goto again
if "%1"=="go" goto next

regplan new %1 %2 %3
if errorlevel 1 goto end
call regstep
it8dos cards %SU% list=cards.bat
if errorlevel 6 goto nosetup
if errorlevel 5 goto nosetup
if errorlevel 4 goto again
if errorlevel 1 goto nosetup
echo.
echo Looking for a disk on an IDE port ...
id8888
if errorlevel 1 goto noide
echo set IDE=yes>> cards.bat
id8888 /u
:noide
if "%SU%"=="" goto noscsi
call cards
if not "%GUS%"=="" goto noscsi
echo Looking for a disk on a SCSI card ...
hd8888
if errorlevel 1 goto noscsi
echo set SCSI=yes>> cards.bat
hd8888 /u
:noscsi
for %%v in (FDC NE2K GUS PGUS SB SBPNP IDE SCSI) do set %%v=
regplan plan

:next
regplan next
if errorlevel 2 goto end
if errorlevel 1 goto done
call regstep
echo WAIT  the card setup did not work, see IT8DOS.LOG: it needs a power-off > %REP%
it8dos setup %SU%
if errorlevel 1 goto after
if "%PMODE%"=="" goto run
echo WAIT  the PicoGUS's mode %PMODE% is saved, it needs a power-off > %REP%
it8dos mode %PMODE%
if errorlevel 4 goto nomode
if errorlevel 3 goto after
if errorlevel 1 goto nomode
echo RESULT: FAIL, a card did not answer, see IT8DOS.LOG. Power off at the wall for 30 seconds. > %REP%
:run
rem the search sets a Plug and Play or Sound Blaster 16 card up, after each start and each switch
it8dos cards %SU%
if errorlevel 6 goto after
del %REP%
goto s_%STEP%

:nomode
echo FAIL  PicoGUS mode %PMODE%: see IT8DOS.LOG. Power off at the wall for 30 seconds. > %REP%
echo RESULT: FAIL >> %REP%
goto after

:s_main
call regress %ARG%
goto after
:s_ide
call regide ide %ARG% %NONET%
goto after
:s_scsiboot
call regide scsi %ARG% %NONET%
goto after
:s_mode
call pgmode %ARG%
goto after

:s_ram
set GKEYS=5,50,44,15
call doomgus ram -config default.cfg -skill 1 -warp 1 1
set GKEYS=
gus8888 /c=Doom from memory >> %REP%
echo RESULT: done >> %REP%
rd8888 /s >> %REP%
gus8888 /s >> %REP%
goto after

:s_scsi
hd8888
if errorlevel 1 goto nohd
echo set SCSI=yes>> cards.bat
hd8888 /u
call regress scsi %ARG%
goto after
:nohd
echo RESULT: SKIP, hd8888 found no disk on a SCSI card >> %REP%
goto after

:s_two
set H1=
set H2=
set HD=
id8888
if errorlevel 1 goto twobad
id8888 /set > sethd.bat
call sethd
set H1=%HD%
set HD=
hd8888
if errorlevel 1 goto twobad
hd8888 /set > sethd.bat
call sethd
set H2=%HD%
echo .... SCSI and IDE disk: started >> %REP%
hdtest %H1% %H2% >> %REP%
echo .... Sound Blaster and both disks: started >> %REP%
call gusload /sb
gus8888 /set >nul
if errorlevel 3 goto twonosb
if not errorlevel 2 goto twonosb
set DOS4G=quiet
sbtest4 %H1% %H2% >> %REP%
echo .... Sound Blaster, floppy, network and both disks: started >> %REP%
set F=
set N=
fd8888
if not errorlevel 1 set F=flop
if "%NONET%"=="" ne8888
if "%NONET%"=="" if not errorlevel 1 set N=net
sbtest %F% %N% %H1% %H2% >> %REP%
if "%N%"=="net" ne8888 /u
if "%F%"=="flop" fd8888 /u
set F=
set N=
set DOS4G=
goto twoend
:twonosb
echo SKIP  Sound Blaster and both disks   no Sound Blaster for it >> %REP%
goto twoend
:twobad
echo FAIL  SCSI and IDE disk         id8888 or hd8888 did not load >> %REP%
:twoend
echo RESULT: done >> %REP%
id8888 /s >> %REP%
hd8888 /s >> %REP%
goto after

:s_back
echo PASS  the PicoGUS is in %PMODE% mode again > %REP%
echo RESULT: done >> %REP%

:after
c:
cd \
regplan after
if errorlevel 2 goto end
if errorlevel 1 goto done
it8dos reboot
goto end

:done
regplan end
echo Finished. Bring back REGALL.TXT and IT8DOS.LOG.
goto end
:stop
regplan end
echo The run is over. What it did so far is in REGALL.TXT.
goto end
:nosetup
regplan end
echo The card setup failed: see above. Power off at the wall for 30 seconds, then: regress all
echo If it fails again, try: regress all noscsi
goto end
:again
echo gus8888 or JEMMEX is loaded already. Restart the PC, then type: regress all
echo or, to go on with a run: regall go
:end

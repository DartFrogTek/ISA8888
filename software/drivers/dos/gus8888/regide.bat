@echo off
rem The PC starts from the CompactFlash card or hard disk on a Sound Blaster's IDE port, or from
rem the disk on a SCSI card, and everything is tested from there.  Type on the DOS stick, first
rem after the power was off:
rem   regress ide           or: regress ide nonet
rem   regress ide sb        the sound comes from the Sound Blaster and not from the GUS
rem   regide scsi sb        the same with a SCSI card's disk: its ports are the GUS's too
rem First the cards, from the stick.  Then ideboot copies the drivers and the games to the disk
rem and starts it, and its AUTOEXEC.BAT goes on here with "go".  The report is REGIDE.TXT, on the
rem disk and on the stick.  A DOS disk with some files must be in A:.  Nothing is written to it.
c:
cd \
set PATH=C:\
if "%1"=="go" goto go

gus8888 /s >nul
if not errorlevel 1 goto again
set DSK=ide
set NET=net
set SND=gus
set BAD=
:args
if "%1"=="scsi" set DSK=scsi
if "%1"=="nonet" set NET=nonet
if "%1"=="sb" set SND=sb
if "%1"=="none" set SND=none
shift
if not "%1"=="" goto args
if exist regide.old del regide.old
if exist regide.txt ren regide.txt regide.old
if exist idestick.on del idestick.on
echo ISA8888 regression on DOS, started from the %DSK% disk, sound: %SND% > regide.txt
date /t >> regide.txt
time /t >> regide.txt
ver >> regide.txt
rem regress all has looked at the cards already
if exist regall.on goto boot
echo .... cards, from the stick: started >> regide.txt
if "%DSK%"=="scsi" it8dos setup scsi
it8dos test sum=regide.txt
if errorlevel 6 goto dead
rem 5 = a test failed, 4 = JEMMEX or EMM386
if errorlevel 5 goto cardbad
if errorlevel 4 goto v86
if not errorlevel 1 goto cardend
:cardbad
set BAD=bad
:cardend
if "%BAD%"=="bad" echo FAIL  cards on the stick       see above and IT8DOS.LOG >> regide.txt
:boot
echo .... start from the %DSK% disk: started >> regide.txt
echo here > idestick.on
call ideboot %DSK% test %NET% %SND% %BAD%
rem only when it did not start
del idestick.on
echo FAIL  start from the disk      ideboot stopped, see the screen >> regide.txt
echo RESULT: FAIL >> regide.txt
type regide.txt
goto end

rem regide go id8888|hd8888 net|nonet gus|sb|none [bad]
:go
set DRV=%2
set NET=1
if "%3"=="nonet" set NET=
set SND=%4
set BAD=
rem a FAIL from the part on the stick counts
if "%5"=="bad" set BAD=1
echo PASS  start from the disk      DOS runs from it as C: >> regide.txt
for %%f in (fd2.txt ne2.txt id.txt) do if exist %%f del %%f

echo .... the disk alone: started >> regide.txt
hdtest c: >> regide.txt
if errorlevel 1 set BAD=1
if "%SND%"=="sb" goto sb
if "%SND%"=="none" goto none

echo .... GUS for DOS programs: started >> regide.txt
set ULTRADIR=C:\DOOM\ULTRASND
call gusload
gus8888 /s >nul
if errorlevel 1 goto nogus
gus8888 /set >nul
if errorlevel 2 goto notgus
gustest >> regide.txt
if errorlevel 1 set BAD=1

echo .... GUS, floppy and disk in one program: started >> regide.txt
fd8888
if errorlevel 1 goto nofd
gusflop C: >> regide.txt
if errorlevel 1 set BAD=1
set DOS4G=quiet
gusflop4 C: kb=256 >> regide.txt
if errorlevel 1 set BAD=1
set DOS4G=
if "%NET%"=="" goto nonet
echo .... GUS, floppy, network and disk in one program: started >> regide.txt
ne8888
if errorlevel 1 goto noned
gusflop net C: kb=256 >> regide.txt
if errorlevel 1 set BAD=1
ne8888 /s > ne2.txt
ne8888 /u
goto netend
:noned
echo SKIP  network card             no NE2000, or ne8888 did not load >> regide.txt
goto netend
:nonet
echo SKIP  network card             nonet >> regide.txt
:netend
fd8888 /s > fd2.txt
fd8888 /u
if not errorlevel 1 goto ram
echo FAIL  GUS, floppy and disk     fd8888 did not unload >> regide.txt
set BAD=1
goto ram
:nofd
echo FAIL  GUS, floppy and disk     fd8888 did not load >> regide.txt
set BAD=1
goto ram

:none
echo SKIP  sound                    no card for it >> regide.txt
jemmex load
goto ram

:sb
echo .... Sound Blaster for DOS programs: started >> regide.txt
set KIND=/sb
if "%DRV%"=="hd8888" set KIND=/dma16
call gusload %KIND%
set KIND=
gus8888 /s >nul
if errorlevel 1 goto nogus
gus8888 /set >nul
if errorlevel 3 goto notsb
if not errorlevel 2 goto notsb
set DOS4G=quiet
echo .... Sound Blaster and disk in one program: started >> regide.txt
sbtest4 C: >> regide.txt
if errorlevel 1 set BAD=1
echo .... Sound Blaster, floppy, network and disk in one program: started >> regide.txt
set FL=flop
fd8888
if errorlevel 1 set FL=
if "%FL%"=="" echo SKIP  floppy                   fd8888 did not load >> regide.txt
if "%NET%"=="" goto sball
ne8888
if errorlevel 1 set NET=
if "%NET%"=="" echo SKIP  network card             no NE2000, or ne8888 did not load >> regide.txt
if "%NET%"=="1" set NET=net
:sball
sbtest %FL% %NET% C: >> regide.txt
if errorlevel 1 set BAD=1
set DOS4G=
if "%NET%"=="" goto sbnet
ne8888 /s > ne2.txt
ne8888 /u
:sbnet
if "%FL%"=="" goto ram
fd8888 /s > fd2.txt
fd8888 /u
if not errorlevel 1 goto ram
echo FAIL  Sound Blaster and floppy fd8888 did not unload >> regide.txt
set BAD=1
goto ram
:notsb
echo FAIL  Sound Blaster            gus8888 found none >> regide.txt
set BAD=1

:ram
echo .... RAM disk: started >> regide.txt
set RD=
rd8888
if errorlevel 1 goto noram
rd8888 /set > setrd.bat
call setrd
del setrd.bat
hdtest %RD% >> regide.txt
if errorlevel 1 set BAD=1
rd8888 /u
if not errorlevel 1 goto doom
:noram
echo FAIL  RAM disk                 rd8888 did not load or unload >> regide.txt
set BAD=1

:doom
if "%SND%"=="none" goto sum
gus8888 /s >nul
if errorlevel 1 goto sum
if not exist doom\doom.exe goto nodoom
if exist doom\copying.txt goto nodoom
echo .... Doom from the disk: started >> regide.txt
set CFG=default.cfg
if "%SND%"=="sb" set CFG=doomsbm.cfg
if "%SND%"=="sb" if "%BLASTER%"=="A220 I5 D3 H3 T6" set CFG=doomsbg.cfg
gus8888 /g=5,50,44,15
cd \doom
doom -config %CFG% -skill 1 -warp 1 1
cd \
set CFG=
gus8888 /c=Doom from the disk >> regide.txt
if errorlevel 1 set BAD=1
goto duke
:nodoom
echo SKIP  Doom                     not on the disk >> regide.txt
:duke
if not exist duke3d\duke3d.exe goto noduke
if exist duke3d\copying.txt goto noduke
rem its Sound Blaster setup is for DMA 1 and 5
if "%SND%"=="sb" if not "%BLASTER%"=="A220 I5 D1 H5 T6" goto noduke
echo .... Duke Nukem 3D from the disk: started >> regide.txt
cd \duke3d
if "%SND%"=="gus" if exist duke3d.gus copy /y duke3d.gus duke3d.cfg
if "%SND%"=="sb" if exist duke3d.sb copy /y duke3d.sb duke3d.cfg
gus8888 /g=5,60,44,15
duke3d /v1 /l1 /s1
if exist duke3d.gus copy /y duke3d.gus duke3d.cfg
cd \
gus8888 /c=Duke Nukem 3D from the disk >> regide.txt
if errorlevel 1 set BAD=1
goto rott
:noduke
echo SKIP  Duke Nukem 3D            not on the disk, or not set up for this sound card >> regide.txt
:rott
if not exist rott\rott.exe goto norott
if exist rott\copying.txt goto norott
if not "%SND%"=="gus" goto norott
echo .... Rise of the Triad from the disk: started >> regide.txt
gus8888 /g=26,80,44,15+31,1C,1C,1C-02
cd \rott
rott nowait
cd \
gus8888 /c=Rise of the Triad from the disk >> regide.txt
if errorlevel 1 set BAD=1
goto sum
:norott
echo SKIP  Rise of the Triad        not on the disk, or not set up for this sound card >> regide.txt
goto sum
:notgus
echo SKIP  GUS for DOS programs     no card in GUS mode >> regide.txt
goto sum
:nogus
echo FAIL  GUS for DOS programs     gus8888 did not load, it says: >> regide.txt
set BAD=1
gus8888 >> regide.txt

:sum
%DRV% /s > id.txt
if not errorlevel 1 goto idok
echo FAIL  the disk                 calls that failed, see below >> regide.txt
set BAD=1
:idok
if "%BAD%"=="" echo RESULT: PASS >> regide.txt
if not "%BAD%"=="" echo RESULT: FAIL >> regide.txt
echo --- %DRV% >> regide.txt
type id.txt >> regide.txt
if exist fd2.txt echo --- fd8888 >> regide.txt
if exist fd2.txt type fd2.txt >> regide.txt
if exist ne2.txt echo --- ne8888 >> regide.txt
if exist ne2.txt type ne2.txt >> regide.txt
echo --- gus8888 >> regide.txt
gus8888 /s >> regide.txt
cls
type regide.txt
set TO=
for %%d in (D E F G H I J) do if exist %%d:\idestick.on set TO=%%d:
if "%TO%"=="" goto nostick
copy /y regide.txt %TO%\ >nul
del %TO%\idestick.on
if exist %TO%\regall.on goto more
echo Finished. Bring back REGIDE.TXT and IT8DOS.LOG, both are on the stick.
goto end
:more
echo regress all goes on: the PC restarts.
it8dos reboot
goto end
:nostick
echo Finished. Bring back C:\REGIDE.TXT: the stick was not found.
goto end

:dead
echo RESULT: FAIL, card access stopped. Power off at the wall for 30 seconds. >> regide.txt
type regide.txt
goto end
:v86
echo RESULT: not run, JEMMEX is loaded already. Restart the PC first. >> regide.txt
:again
echo gus8888 or JEMMEX is loaded already. Power off for 30 seconds, then: regress ide
:end

@echo off
rem Open Watcom 1.9/2.0 real-mode DOS build
rem Keeps object files, error files, and final EXE out of the source dir.

setlocal
set SELF=%~f0
if "%WATCOM%"=="" call "%~dp0start_watcom_here.bat"
cd /d "%~dp0"
if "%WATCOM%"=="" exit /b 1

set OBJDIR=build\obj
set ERRDIR=build\err
set DISTDIR=dist
set EXE=%DISTDIR%\it8dos.exe

if /I "%1"=="clean" goto clean
if /I "%1"=="rebuild" goto rebuild

goto build

:rebuild
call "%SELF%" clean
if errorlevel 1 goto fail

goto build

:build
if not exist build mkdir build
if not exist %OBJDIR% mkdir %OBJDIR%
if not exist %ERRDIR% mkdir %ERRDIR%
if not exist %DISTDIR% mkdir %DISTDIR%
rem no old programs behind a build that fails: copy_to_stick.bat would take them
for %%f in (it8dos fd8888 ne8888 nettest hd8888 id8888 rd8888 hdtest cd8888 cdtest) do if exist %DISTDIR%\%%f.exe del /q %DISTDIR%\%%f.exe

echo Building objects...
echo CPU target: 386 real-mode DOS, using -3
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dosmain.obj   -fr=%ERRDIR%\dosmain.err   dosmain.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_pci.obj   -fr=%ERRDIR%\dos_pci.err   dos_pci.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_io.obj    -fr=%ERRDIR%\dos_io.err    dos_io.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_dma.obj   -fr=%ERRDIR%\dos_dma.err   dos_dma.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_ddma.obj  -fr=%ERRDIR%\dos_ddma.err  dos_ddma.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_vdma.obj  -fr=%ERRDIR%\dos_vdma.err  dos_vdma.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_svc.obj   -fr=%ERRDIR%\dos_svc.err   dos_svc.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_cards.obj -fr=%ERRDIR%\dos_cards.err dos_cards.c
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -bt=dos -fo=%OBJDIR%\dos_sim.obj   -fr=%ERRDIR%\dos_sim.err   dos_sim.c
if errorlevel 1 goto fail

echo Linking %EXE%...
wcl -q -wx -ml -3 -bt=dos -lr -k8192 -fe=%EXE% ^
  %OBJDIR%\dosmain.obj ^
  %OBJDIR%\dos_pci.obj ^
  %OBJDIR%\dos_io.obj ^
  %OBJDIR%\dos_dma.obj ^
  %OBJDIR%\dos_ddma.obj ^
  %OBJDIR%\dos_vdma.obj ^
  %OBJDIR%\dos_svc.obj ^
  %OBJDIR%\dos_cards.obj ^
  %OBJDIR%\dos_sim.obj
if errorlevel 1 goto fail

echo Building %DISTDIR%\fd8888.exe...
rem it8trans.lnk: the code that does not stay in memory comes last (it8trans.h)
wcl -q -wx -c -ml -3 -s -os -zc -bt=dos -fo=%OBJDIR%\fd8888.obj -fr=%ERRDIR%\fd8888.err fd8888.c
if errorlevel 1 goto fail
wlink op q,stack=2048 system dos file %OBJDIR%\fd8888.obj name %DISTDIR%\fd8888.exe @it8trans.lnk
if errorlevel 1 goto fail
echo Building %DISTDIR%\ne8888.exe and its test...
wcl -q -wx -c -ml -3 -s -os -zu -zc -bt=dos -fo=%OBJDIR%\ne8888.obj -fr=%ERRDIR%\ne8888.err ne8888.c
if errorlevel 1 goto fail
wlink op q,stack=1024 system dos file %OBJDIR%\ne8888.obj name %DISTDIR%\ne8888.exe @it8trans.lnk
if errorlevel 1 goto fail
wcl -q -wx -ml -2 -s -zu -bt=dos -lr -fo=%OBJDIR%\nettest.obj -fr=%ERRDIR%\nettest.err -fe=%DISTDIR%\nettest.exe nettest.c
if errorlevel 1 goto fail
echo Building %DISTDIR%\hd8888.exe and its test...
wcl -q -wx -c -ml -3 -s -os -zu -zc -bt=dos -fo=%OBJDIR%\hd8888.obj -fr=%ERRDIR%\hd8888.err hd8888.c
if errorlevel 1 goto fail
wlink op q,stack=4096 system dos file %OBJDIR%\hd8888.obj name %DISTDIR%\hd8888.exe @it8trans.lnk
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -s -os -zu -zc -bt=dos -fo=%OBJDIR%\id8888.obj -fr=%ERRDIR%\id8888.err id8888.c
if errorlevel 1 goto fail
wlink op q,stack=6144 system dos file %OBJDIR%\id8888.obj name %DISTDIR%\id8888.exe @it8trans.lnk
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -s -os -zu -zc -bt=dos -fo=%OBJDIR%\rd8888.obj -fr=%ERRDIR%\rd8888.err rd8888.c
if errorlevel 1 goto fail
wlink op q,stack=2048 system dos file %OBJDIR%\rd8888.obj name %DISTDIR%\rd8888.exe @it8trans.lnk
if errorlevel 1 goto fail
wcl -q -wx -ml -2 -bt=dos -lr -fo=%OBJDIR%\hdtest.obj -fr=%ERRDIR%\hdtest.err -fe=%DISTDIR%\hdtest.exe hdtest.c
if errorlevel 1 goto fail
echo Building %DISTDIR%\cd8888.exe and its test...
wcl -q -wx -c -ml -3 -s -os -zu -zc -bt=dos -fo=%OBJDIR%\cd8888.obj -fr=%ERRDIR%\cd8888.err cd8888.c
if errorlevel 1 goto fail
wlink op q,stack=2048 system dos file %OBJDIR%\cd8888.obj name %DISTDIR%\cd8888.exe @it8trans.lnk
if errorlevel 1 goto fail
wcl -q -wx -ml -3 -s -k4096 -bt=dos -lr -fo=%OBJDIR%\cdtest.obj -fr=%ERRDIR%\cdtest.err -fe=%DISTDIR%\cdtest.exe cdtest.c
if errorlevel 1 goto fail
if /I "%1"=="sim" goto sim

echo.
echo Build OK: %EXE%, and fd8888.exe, ne8888.exe, nettest.exe, hd8888.exe, id8888.exe, rd8888.exe, hdtest.exe, cd8888.exe and cdtest.exe in %DISTDIR%
goto done

:sim
rem fd8888 with a simulated card, to be run in an emulator (fd8888_sim.c)
if not exist %OBJDIR%\sim mkdir %OBJDIR%\sim
for %%f in (fd8888 dos_sim dos_io dos_pci) do (
  wcl -q -wx -c -ml -3 -s -os -zc -bt=dos -dFD_SIM -fo=%OBJDIR%\sim\%%f.obj -fr=%ERRDIR%\sim_%%f.err %%f.c
  if errorlevel 1 goto fail
)
wlink op q,stack=2048 system dos file %OBJDIR%\sim\fd8888.obj,%OBJDIR%\sim\dos_sim.obj,%OBJDIR%\sim\dos_io.obj,%OBJDIR%\sim\dos_pci.obj name %DISTDIR%\fd8888s.exe @it8trans.lnk
if errorlevel 1 goto fail
echo.
echo Build OK: %DISTDIR%\fd8888s.exe
goto done

:clean
echo Cleaning build output...
if exist %OBJDIR%\*.obj del /q %OBJDIR%\*.obj
if exist %ERRDIR%\*.err del /q %ERRDIR%\*.err
if exist %OBJDIR%\sim\*.obj del /q %OBJDIR%\sim\*.obj
if exist %DISTDIR%\it8dos.exe del /q %DISTDIR%\it8dos.exe
if exist %DISTDIR%\fd8888.exe del /q %DISTDIR%\fd8888.exe
if exist %DISTDIR%\ne8888.exe del /q %DISTDIR%\ne8888.exe
if exist %DISTDIR%\nettest.exe del /q %DISTDIR%\nettest.exe
if exist %DISTDIR%\hd8888.exe del /q %DISTDIR%\hd8888.exe
if exist %DISTDIR%\id8888.exe del /q %DISTDIR%\id8888.exe
if exist %DISTDIR%\rd8888.exe del /q %DISTDIR%\rd8888.exe
if exist %DISTDIR%\hdtest.exe del /q %DISTDIR%\hdtest.exe
if exist %DISTDIR%\cd8888.exe del /q %DISTDIR%\cd8888.exe
if exist %DISTDIR%\cdtest.exe del /q %DISTDIR%\cdtest.exe
if exist %DISTDIR%\fd8888s.exe del /q %DISTDIR%\fd8888s.exe
rem Remove common accidental source-dir outputs from the old one-line build.
if exist *.obj del /q *.obj
if exist *.err del /q *.err
if exist it8dos.exe del /q it8dos.exe
if exist it8dos.map del /q it8dos.map
echo Clean OK.
goto done

:fail
echo.
echo Build FAILED. Check %ERRDIR% for .err files.
exit /b 1

:done
endlocal

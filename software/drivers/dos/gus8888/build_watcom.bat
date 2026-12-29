@echo off
rem gus8888.exe with Open Watcom (32-bit code behind a 16-bit loader).
rem   build_watcom.bat          the program for the card
rem   build_watcom.bat sim      gus8888s.exe, for DOSBox-X with its own GUS at 260h
setlocal
if "%WATCOM%"=="" if exist C:\WATCOM\H\stdio.h call "%~dp0..\it8dos\start_watcom_here.bat"
cd /d "%~dp0"

if "%WATCOM%"=="" (
  echo Start this from an Open Watcom command prompt: WATCOM is not set.
  exit /b 1
)
if not exist "%WATCOM%\lib386\dos\clib3r.lib" (
  echo Open Watcom has no 32-bit DOS libraries here. Install its "DOS 32-bit" target.
  exit /b 1
)

set CORE=..\..\..\core
set OBJ=build\obj
set NAME=gus8888
set DEFS=
if /I "%~1"=="sim" (
  set NAME=gus8888s
  set DEFS=-dGUS_SIM
  set OBJ=build\sim
)
if not exist %OBJ% mkdir %OBJ%
if not exist dist mkdir dist

set CF=-q -zq -wx -mf -5r -s -os -za99 -bt=dos -zl %DEFS%
for %%f in (cards\isa8888_bridge cards\isa8888_dosfront cards\isa8888_pair hw\vdma8237 hw\service_hw hw\ddma hw\it8888_cfg hw\setup hw\pci_path cards\isa8888_find cards\isa8888_mem cards\isa8888_gf1 cards\isa8888_pgus cards\isa8888_mke) do (
  wcc386 %CF% -fo=%OBJ%\%%~nf.obj -fr=%OBJ%\%%~nf.err %CORE%\%%f.c
  if errorlevel 1 goto fail
)
wcc386 %CF% -fo=%OBJ%\gus8888.obj -fr=%OBJ%\gus8888.err gus8888.c
if errorlevel 1 goto fail
wasm -q -zq -fo=%OBJ%\gus_pm.obj -fr=%OBJ%\gus_pm.err gus_pm.asm
if errorlevel 1 goto fail
wasm -q -zq -fo=%OBJ%\gus_ldr.obj -fr=%OBJ%\gus_ldr.err gus_ldr.asm
if errorlevel 1 goto fail

rem The linker's warnings W1014 (no stack) and W1023 (no start address) are normal here.
wlink op q format dos file %OBJ%\gus_ldr.obj name %OBJ%\ldr.exe
if errorlevel 1 goto fail
wlink op q,map=%OBJ%\gus8888.map,nod,offset=0 format raw bin libpath '%WATCOM%\lib386\dos' library clib3r file %OBJ%\gus_pm.obj,%OBJ%\gus8888.obj,%OBJ%\isa8888_bridge.obj,%OBJ%\isa8888_dosfront.obj,%OBJ%\isa8888_pair.obj,%OBJ%\vdma8237.obj,%OBJ%\service_hw.obj,%OBJ%\ddma.obj,%OBJ%\it8888_cfg.obj,%OBJ%\setup.obj,%OBJ%\pci_path.obj,%OBJ%\isa8888_find.obj,%OBJ%\isa8888_mem.obj,%OBJ%\isa8888_gf1.obj,%OBJ%\isa8888_pgus.obj,%OBJ%\isa8888_mke.obj name %OBJ%\gus.bin
if errorlevel 1 goto fail
copy /b /y %OBJ%\ldr.exe+%OBJ%\gus.bin dist\%NAME%.exe >nul
if errorlevel 1 goto fail
copy /y gusload.bat dist\ >nul
rem a GUS test that runs in real mode, for regress.bat
wcl -q -ml -3 -bt=dos -fo=%OBJ%\gustest.obj -fr=%OBJ%\gustest.err -fe=dist\gustest.exe gustest.c
if errorlevel 1 goto fail
wcl -q -ml -2 -s -zu -bt=dos -fo=%OBJ%\gusflop.obj -fr=%OBJ%\gusflop.err -fe=dist\gusflop.exe gusflop.c
if errorlevel 1 goto fail
wcl386 -q -3r -s -l=dos4g -fo=%OBJ%\gusflop4.obj -fr=%OBJ%\gusflop4.err -fe=dist\gusflop4.exe gusflop.c
if errorlevel 1 goto fail
rem the PicoGUS's other parts, for regress.bat and pgmode.bat
wcl -q -ml -2 -s -bt=dos -fo=%OBJ%\pgtest.obj -fr=%OBJ%\pgtest.err -fe=dist\pgtest.exe pgtest.c
if errorlevel 1 goto fail
wcl386 -q -3r -s -l=dos4g -fo=%OBJ%\pgtest4.obj -fr=%OBJ%\pgtest4.err -fe=dist\pgtest4.exe pgtest.c
if errorlevel 1 goto fail
rem the Sound Blaster, for pgmode.bat
wcl -q -ml -2 -s -zu -bt=dos -fo=%OBJ%\sbtest.obj -fr=%OBJ%\sbtest.err -fe=dist\sbtest.exe sbtest.c
if errorlevel 1 goto fail
wcl386 -q -3r -s -l=dos4g -fo=%OBJ%\sbtest4.obj -fr=%OBJ%\sbtest4.err -fe=dist\sbtest4.exe sbtest.c
if errorlevel 1 goto fail
rem gus16: for games with a 16-bit DOS extender, and the two tests that run like one
set C2=-q -zq -ms -3 -s -bt=dos
wcc %C2% -wx -os -fo=%OBJ%\gus16.obj -fr=%OBJ%\gus16.err gus16.c
if errorlevel 1 goto fail
wasm -q -zq -fo=%OBJ%\gus16_pm.obj -fr=%OBJ%\gus16_pm.err gus16_pm.asm
if errorlevel 1 goto fail
wlink op q,stack=1024 system dos file %OBJ%\gus16.obj,%OBJ%\gus16_pm.obj name dist\gus16.exe
if errorlevel 1 goto fail
wasm -q -zq -fo=%OBJ%\pm16.obj -fr=%OBJ%\pm16.err pm16.asm
if errorlevel 1 goto fail
rem The linker warning W1027 (__GETDS) is normal here.
for %%f in (gustest sbtest) do (
  wcc %C2% -dPM16 -fo=%OBJ%\%%f2.obj -fr=%OBJ%\%%f2.err %%f.c
  if errorlevel 1 goto fail
  wlink op q system dos file %OBJ%\%%f2.obj,%OBJ%\pm16.obj name dist\%%f2.exe
  if errorlevel 1 goto fail
)
copy /y "%WATCOM%\binw\dos4gw.exe" dist\ >nul
if errorlevel 1 goto fail
echo Build OK: dist\%NAME%.exe, gustest.exe, gusflop.exe, gusflop4.exe, pgtest.exe, pgtest4.exe, sbtest.exe, sbtest4.exe, gus16.exe, gustest2.exe and sbtest2.exe
exit /b 0

:fail
echo Build FAILED. The .err files are in %OBJ%.
exit /b 1

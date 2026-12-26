@echo off
rem gus8888.exe with Open Watcom (32-bit code behind a 16-bit loader).
rem   build_watcom.bat          the program for the card
rem   build_watcom.bat sim      gus8888s.exe, for DOSBox-X with its own GUS at 260h
setlocal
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
for %%f in (cards\isa8888_bridge cards\isa8888_dosfront hw\vdma8237 hw\service_hw hw\ddma hw\it8888_cfg hw\setup hw\pci_path) do (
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
wlink op q,map=%OBJ%\gus8888.map,nod,offset=0 format raw bin libpath '%WATCOM%\lib386\dos' library clib3r file %OBJ%\gus_pm.obj,%OBJ%\gus8888.obj,%OBJ%\isa8888_bridge.obj,%OBJ%\isa8888_dosfront.obj,%OBJ%\vdma8237.obj,%OBJ%\service_hw.obj,%OBJ%\ddma.obj,%OBJ%\it8888_cfg.obj,%OBJ%\setup.obj,%OBJ%\pci_path.obj name %OBJ%\gus.bin
if errorlevel 1 goto fail
copy /b /y %OBJ%\ldr.exe+%OBJ%\gus.bin dist\%NAME%.exe >nul
if errorlevel 1 goto fail
copy /y gusload.bat dist\ >nul
rem a GUS test that runs in real mode, for regress.bat
wcl -q -ml -3 -bt=dos -fo=%OBJ%\gustest.obj -fr=%OBJ%\gustest.err -fe=dist\gustest.exe gustest.c
if errorlevel 1 goto fail
echo Build OK: dist\%NAME%.exe and dist\gustest.exe
exit /b 0

:fail
echo Build FAILED. The .err files are in %OBJ%.
exit /b 1

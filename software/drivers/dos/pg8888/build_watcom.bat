@echo off
rem pg8888.exe and its test with Open Watcom (32-bit code behind a 16-bit loader).
setlocal
if "%WATCOM%"=="" call "%~dp0..\it8dos\start_watcom_here.bat"
cd /d "%~dp0"
if "%WATCOM%"=="" exit /b 1
if not exist "%WATCOM%\lib386\dos\clib3r.lib" (
  echo Open Watcom has no 32-bit DOS libraries here. Install its "DOS 32-bit" target.
  exit /b 1
)

set OBJ=build\obj
if not exist %OBJ% mkdir %OBJ%
if not exist dist mkdir dist
for %%f in (pg8888 pgmodes pgmodes4) do if exist dist\%%f.exe del /q dist\%%f.exe

wasm -q -wx -zq -fo=%OBJ%\pg_res.obj -fr=%OBJ%\pg_res.err pg_res.asm
if errorlevel 1 goto fail
wasm -q -wx -zq -fo=%OBJ%\pg_ent.obj -fr=%OBJ%\pg_ent.err pg_core.asm
if errorlevel 1 goto fail
wcc386 -q -zq -wx -mf -5r -s -oneatx -za99 -bt=dos -zl -fo=%OBJ%\pg_core.obj -fr=%OBJ%\pg_core.err pg_core.c
if errorlevel 1 goto fail
wlink op q,nod,offset=0 format raw bin libpath '%WATCOM%\lib386\dos' library clib3r file %OBJ%\pg_ent.obj,%OBJ%\pg_core.obj name %OBJ%\pg_core.bin
if errorlevel 1 goto fail
wcl -q -wx -c -ml -3 -s -os -zc -bt=dos -fo=%OBJ%\pg8888.obj -fr=%OBJ%\pg8888.err pg8888.c
if errorlevel 1 goto fail
wlink op q,stack=4096 system dos file %OBJ%\pg8888.obj,%OBJ%\pg_res.obj name %OBJ%\load.exe
if errorlevel 1 goto fail
copy /b /y %OBJ%\load.exe+%OBJ%\pg_core.bin dist\pg8888.exe >nul
if errorlevel 1 goto fail
rem the test, for real mode and for DOS4GW
wcl -q -wx -ml -3 -s -ox -zu -bt=dos -fo=%OBJ%\pgmodes.obj -fr=%OBJ%\pgmodes.err -fe=dist\pgmodes.exe pgmodes.c
if errorlevel 1 goto fail
wcl386 -q -wx -3r -s -ox -l=dos4g -fo=%OBJ%\pgmodes4.obj -fr=%OBJ%\pgmodes4.err -fe=dist\pgmodes4.exe pgmodes.c
if errorlevel 1 goto fail
copy /y "%WATCOM%\binw\dos4gw.exe" dist\ >nul
if errorlevel 1 goto fail
echo Build OK: dist\pg8888.exe, pgmodes.exe and pgmodes4.exe
exit /b 0

:fail
echo Build FAILED. The .err files are in %OBJ%.
exit /b 1

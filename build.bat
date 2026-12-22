@echo off
rem Builds the mod (build\dinput8.dll). Needs Visual Studio with the C++ tools.
setlocal
cd /d "%~dp0"
call "%~dp0vcvars.bat" || exit /b 1
if not exist build mkdir build
cl /nologo /LD /O2 /MT /W3 /D_CRT_SECURE_NO_WARNINGS src\fakehmd\fakehmd.c src\fakehmd\mp_net.c src\fakehmd\mp_events.c src\fakehmd\mp_jack.c src\fakehmd\mp_menu.c /Fobuild\ /Fe:build\dinput8.dll ^
   /link /NOLOGO /DEF:src\fakehmd\dinput8.def d3d11.lib user32.lib || exit /b 1
echo BUILD OK

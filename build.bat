@echo off
rem Builds the mod (build\dinput8.dll). Needs Visual Studio with the C++ tools.
setlocal
cd /d "%~dp0"
call "%~dp0vcvars.bat" || exit /b 1
if not exist build mkdir build
rem version.txt -> build\ver.h -> file properties of the DLL
set /p V=<version.txt
(echo #define VER_S "%V%"& echo #define VER_N %V:.=,%,0)> build\ver.h
rc /nologo /I build /fo build\version.res src\version.rc || exit /b 1
cl /nologo /LD /O2 /MT /W3 src\fakehmd\fakehmd.c src\fakehmd\mp_net.c src\fakehmd\mp_events.c src\fakehmd\mp_anim.c src\fakehmd\mp_story.c src\fakehmd\mp_names.c src\fakehmd\mp_hands.c src\fakehmd\mp_expr.c src\fakehmd\mp_jack.c src\fakehmd\mp_menu.c src\fakehmd\mp_bots.c /Fobuild\ /Fe:build\dinput8.dll ^
   /link /NOLOGO /DEF:src\fakehmd\dinput8.def build\version.res d3d11.lib user32.lib || exit /b 1
echo BUILD OK

@echo off
rem Builds build\loneecho_photon.dll (online rooms + voice). Needs the Photon Realtime Core SDK 6
rem unpacked in PHOTON_SDK (the folder that contains RealtimeCore\).
setlocal
if "%PHOTON_SDK%"=="" ( echo Set PHOTON_SDK to the folder that contains RealtimeCore\ & exit /b 1 )
if not exist "%PHOTON_SDK%\RealtimeCore\lib" ( echo Photon SDK not found in %PHOTON_SDK% & exit /b 1 )
cd /d "%~dp0"
call "%~dp0vcvars.bat" || exit /b 1
if not exist build mkdir build
rem version.txt -> build\ver.h -> file properties of the DLL
set /p V=<version.txt
(echo #define VER_S "%V%"& echo #define VER_N %V:.=,%,0)> build\ver.h
rc /nologo /I build /fo build\version.res src\version.rc || exit /b 1
set L=_windows_x86_64_release_mt.lib
cl /nologo /LD /O2 /MT /W3 /std:c++20 /EHsc /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /I"%PHOTON_SDK%" src\photon\le_photon.cpp /Fobuild\ /Fe:build\loneecho_photon.dll ^
   /link /NOLOGO /LIBPATH:"%PHOTON_SDK%\RealtimeCore\lib\windows\x86_64" voice%L% PhotonVoice-cpp%L% opus_egpv%L% matchmaking%L% common%L% ^
   LoadBalancing-cpp%L% Photon-cpp%L% Common-cpp%L% build\version.res winhttp.lib Bcrypt.lib ws2_32.lib winmm.lib user32.lib advapi32.lib || exit /b 1
echo PHOTON BUILD OK

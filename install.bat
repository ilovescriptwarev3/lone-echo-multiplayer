@echo off
rem Copies the built mod into Lone Echo. Close the game first.
setlocal
set GAME=C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo
cd /d "%~dp0"
copy /y build\dinput8.dll "%GAME%\bin\win7\dinput8.dll" || exit /b 1
if exist build\loneecho_photon.dll copy /y build\loneecho_photon.dll "%GAME%\bin\win7\loneecho_photon.dll" || exit /b 1
if not exist "%GAME%\bin\win7\loneecho_mp.ini" copy /y loneecho_mp.ini "%GAME%\bin\win7\loneecho_mp.ini"
echo INSTALLED

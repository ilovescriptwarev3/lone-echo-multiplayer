@echo off
rem Builds build\LoneEchoMP-Setup.exe from build\dinput8.dll and build\loneecho_photon.dll.
rem Uses the C# compiler that is part of Windows (.NET Framework 4). "test" = build with test hooks.
setlocal
cd /d "%~dp0"
if not exist build\dinput8.dll ( echo Run build.bat first & exit /b 1 )
if not exist build\loneecho_photon.dll ( echo Run build_photon.bat first & exit /b 1 )
set CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
set OUT=build\LoneEchoMP-Setup.exe
set EXTRA=/target:winexe
if "%1"=="test" ( set OUT=build\setup_test.exe& set EXTRA=/target:exe /define:TEST )
set /p V=<version.txt
echo [assembly: System.Reflection.AssemblyVersion("%V%.0")]> build\ver.cs
"%CSC%" /nologo /optimize /platform:x64 %EXTRA% /out:%OUT% /win32icon:installer\setup.ico ^
  /r:System.Web.Extensions.dll /res:build\dinput8.dll,dinput8.dll /res:build\loneecho_photon.dll,loneecho_photon.dll ^
  /res:loneecho_mp.ini,loneecho_mp.ini /res:version.txt,version.txt installer\Setup.cs build\ver.cs || exit /b 1
echo INSTALLER OK

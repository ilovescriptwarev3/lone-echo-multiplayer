@echo off
rem Sets up the 64-bit C++ compiler of an installed Visual Studio that has the C++ tools.
where cl >nul 2>nul && exit /b 0
set "VCV="
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSW%" for /f "usebackq delims=" %%i in (`"%VSW%" -all -prerelease -products * -property installationPath`) do (
  if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCV=%%i\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCV ( echo Visual Studio C++ tools not found & exit /b 1 )
call "%VCV%" >nul 2>nul
where cl >nul 2>nul || ( echo Could not start the C++ compiler & exit /b 1 )
exit /b 0

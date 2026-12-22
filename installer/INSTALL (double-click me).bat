@echo off
title Lone Echo multiplayer
if not exist "%~dp0install.ps1" (
  echo Unzip the whole folder first: right-click the zip, Extract All. Then run this again.
  pause
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1"
pause

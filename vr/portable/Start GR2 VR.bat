@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Start-GR2-VR.ps1" %*
if errorlevel 1 pause

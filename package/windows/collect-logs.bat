@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\collect-logs.ps1" %*
pause

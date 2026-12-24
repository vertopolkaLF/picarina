@echo off
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0tools\FontLab.ps1"
if errorlevel 1 pause

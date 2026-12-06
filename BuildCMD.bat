@echo off
setlocal DisableDelayedExpansion
set "UEQB_GENERATOR=%~dp0Launcher\BuildCMD.ps1"
if "%~1"=="-ProjectFile" shift
set "UEQB_PROJECT="
if not "%~1"=="" set "UEQB_PROJECT=%~f1"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command "& ([Management.Automation.WildcardPattern]::Escape($env:UEQB_GENERATOR)) -ProjectFile $env:UEQB_PROJECT"
exit /b %errorlevel%

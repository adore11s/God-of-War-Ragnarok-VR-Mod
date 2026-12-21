@echo off
rem ===========================================================================
rem  GOD OF WAR RAGNAROK VR MOD - UNINSTALLER
rem
rem  Moves the mod's own files (xinput1_4.dll, and if you want gowrvr.ini and
rem  gowrvr_logs) and this GOWR_VR_MOD folder to the Recycle Bin. Nothing is deleted
rem  for good, and no game file (GoWR.exe, your saves, ...) is ever touched.
rem
rem  The work is done by tools\gowrvr_setup.ps1 - read it to see every step.
rem ===========================================================================
setlocal
rem  run from the game folder: a folder that is some window's current folder cannot be moved
cd /d "%~dp0.."
rem  one line: this file is moved to the Recycle Bin while it runs
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\gowrvr_setup.ps1" -Mode Uninstall & exit /b 0

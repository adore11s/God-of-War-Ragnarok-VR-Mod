@echo off
rem ===========================================================================
rem  GOD OF WAR RAGNAROK VR MOD - COPY MY SAVE (for a bug report)
rem
rem  Makes a COPY of your God of War Ragnarok saves as a zip file on your Desktop
rem  (GoWR_VR_save_<date>.zip) that you can attach to a bug report. Your saves are
rem  only READ - they are never changed, moved or deleted. Close the game first.
rem
rem  The work is done by tools\gowrvr_setup.ps1 - read it to see every step.
rem ===========================================================================
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\gowrvr_setup.ps1" -Mode Save & exit /b 0

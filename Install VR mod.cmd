@echo off
rem ===========================================================================
rem  GOD OF WAR RAGNAROK VR MOD - INSTALL (run it once)
rem
rem  Put this whole GOWR_VR_MOD folder inside your God of War Ragnarok folder (the
rem  one containing GoWR.exe) and run this file. It copies the mod (xinput1_4.dll)
rem  next to GoWR.exe. After that just start the game as usual - VR starts by itself.
rem
rem  The work is done by tools\gowrvr_setup.ps1 - read it to see every step.
rem ===========================================================================
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\gowrvr_setup.ps1" -Mode Install & exit /b 0

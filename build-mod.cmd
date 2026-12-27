@echo off
rem Builds the code of a mod, data\mods\<name>\code\*.c, *.cpp -> code.dll: build-mod.cmd <name>. Without a name: of every mod.
setlocal
call "%~dp0tools\windows\env.cmd"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\windows\build-mod.ps1" %*

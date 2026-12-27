@echo off
rem Starts the game. Saves, settings and mods are in data\.
setlocal
cd /d "%~dp0"
set "FE9_USER_DIR=%~dp0data"
if not exist data mkdir data
start "" build\port-gfx\fe9_host.exe orig\GFEE01\files

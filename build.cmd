@echo off
rem Builds the game: build\port-gfx\fe9_host.exe. Extra arguments go to tools\windows\build.ps1 (-SkipTu, -Jobs N).
setlocal
call "%~dp0tools\windows\env.cmd"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\windows\build.ps1" %*

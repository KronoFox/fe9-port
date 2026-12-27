@echo off
rem The tools build.cmd and build-mod.cmd use. Set FE9_LLVM_MINGW before if llvm-mingw is elsewhere.
if not defined FE9_LLVM_MINGW set "FE9_LLVM_MINGW=C:\Tools\llvm-mingw-20261215-ucrt-x86_64"
set "VSCM=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%FE9_LLVM_MINGW%\bin;%VSCM%\CMake\bin;%VSCM%\Ninja;%PATH%"

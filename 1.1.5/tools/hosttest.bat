@echo off
rem Test host for the client without the game: builds it, then "python tools\hosttest.py" runs the check.
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\Dll\obj\hosttest mkdir ..\Dll\obj\hosttest
cl /nologo /O2 /EHsc /std:c++20 /utf-8 /W3 hosttest.cpp /Fo..\Dll\obj\hosttest\ /Fe..\bin\clawz-hosttest.exe /link /BASE:0x7F0000000 /DYNAMICBASE:NO || exit /b 1

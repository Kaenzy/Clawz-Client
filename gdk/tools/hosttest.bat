@echo off
rem Test host for the client without the game: builds it, then "python gdk\tools\hosttest.py <version>" runs the checks.
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\obj mkdir ..\obj
if not exist ..\bin mkdir ..\bin
cl /nologo /O2 /EHsc /std:c++20 /utf-8 /W3 hosttest.cpp /Fo..\obj\ /Fe..\bin\clawz-hosttest.exe || exit /b 1
cl /nologo /O2 /EHsc /std:c++20 /utf-8 /W3 hosttest11.cpp /Fo..\obj\ /Fe..\bin\clawz-hosttest11.exe || exit /b 1

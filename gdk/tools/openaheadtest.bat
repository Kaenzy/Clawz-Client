@echo off
rem Builds and runs tools\openaheadtest.cpp (Fast Inventory's packet order, without the game).
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\obj mkdir ..\obj
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /W3 /I..\Dll\src\modules\player openaheadtest.cpp /Fo..\obj\ /Fe..\obj\openaheadtest.exe || exit /b 1
..\obj\openaheadtest.exe

@echo off
rem Builds and runs tools\optionstest.cpp (game options held by modules, without the game).
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\obj mkdir ..\obj
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /W3 /DNOMINMAX /I..\Dll\src\game /I..\..\shared\src\core optionstest.cpp ..\Dll\src\game\playeroptions.cpp /Fo..\obj\ /Fe..\obj\optionstest.exe || exit /b 1
..\obj\optionstest.exe

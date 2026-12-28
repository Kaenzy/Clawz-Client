@echo off
rem Builds and runs tools\enginetest.cpp: enginetest.bat <version> <image.bin>
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\obj\%1 mkdir ..\obj\%1
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DNDEBUG /DNOMINMAX /I..\Dll\src\game /I..\..\%1\Dll\src /I..\..\%1\facts /I..\Dll\deps\entt /I..\..\shared\src\modules enginetest.cpp /Fo..\obj\%1\ /Fe..\obj\%1\enginetest.exe /link /BASE:0x7F0000000 /DYNAMICBASE:NO || exit /b 1
..\obj\%1\enginetest.exe %2

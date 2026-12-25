@echo off
rem Builds packtest.exe (offline shader pack loader check). Needs Dll\obj\shadertools.lib (Dll\build_shaderlibs.bat).
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
set D=..\..\Dll
if not exist %D%\obj\shadertools.lib call %D%\build_shaderlibs.bat || exit /b 1
if not exist obj mkdir obj
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DNDEBUG /DNOMINMAX /DCLAWZ_PACKTEST /W3 /I%D%\src\shaderpack /I%D%\src\game /I%D%\deps\glslang /I%D%\deps\spirv-cross ^
  /Foobj\ packtest.cpp gputest.cpp %D%\src\shaderpack\pack*.cpp %D%\src\shaderpack\chunkmesh.cpp /link /OUT:packtest.exe %D%\obj\shadertools.lib d3dcompiler.lib d3d11.lib dxgi.lib windowscodecs.lib ole32.lib user32.lib

@echo off
rem Builds deps\glslang + deps\spirv-cross into obj\shadertools.lib (used by the Shaders module's shader pack
rem loader: GLSL -> SPIR-V -> HLSL). Slow (~1 min), so build.bat only runs it when the .lib is missing.
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist obj\shadertools mkdir obj\shadertools
set G=deps\glslang
set SC=deps\spirv-cross
cl /nologo /c /O2 /MT /EHsc /std:c++17 /utf-8 /DNDEBUG /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /MP /w ^
  /I%G% /I%SC% /Foobj\shadertools\ ^
  %G%\glslang\MachineIndependent\*.cpp %G%\glslang\MachineIndependent\preprocessor\*.cpp ^
  %G%\glslang\GenericCodeGen\*.cpp %G%\glslang\OSDependent\Windows\ossource.cpp ^
  %G%\glslang\ResourceLimits\ResourceLimits.cpp ^
  %G%\SPIRV\GlslangToSpv.cpp %G%\SPIRV\InReadableOrder.cpp %G%\SPIRV\Logger.cpp %G%\SPIRV\SpvBuilder.cpp ^
  %G%\SPIRV\SpvPostProcess.cpp %G%\SPIRV\doc.cpp %G%\SPIRV\disassemble.cpp %G%\SPIRV\SpvTools.cpp ^
  %SC%\spirv_cross.cpp %SC%\spirv_parser.cpp %SC%\spirv_cross_parsed_ir.cpp %SC%\spirv_cfg.cpp ^
  %SC%\spirv_glsl.cpp %SC%\spirv_hlsl.cpp || exit /b 1
lib /nologo /OUT:obj\shadertools.lib obj\shadertools\*.obj || exit /b 1
echo obj\shadertools.lib built

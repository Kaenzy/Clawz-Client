@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist obj mkdir obj
if not exist ..\bin mkdir ..\bin

rem Shared with the other versions: menu, settings framework, common modules, fonts, ImGui and MinHook.
set S=..\..\shared\src
set IMGUI=..\..\shared\deps\imgui
set MH=..\..\shared\deps\minhook
rem Each source folder is an include path (headers are included by name); new .cpp files in these
rem folders are compiled automatically. File names must be unique across folders (one obj folder).
set SRCDIRS=/Iobj\shaders /Isrc /Isrc\core /Isrc\game /Isrc\gfx /Isrc\ui /Isrc\modules /Isrc\modules\hud /Isrc\shaderpack /Ideps\glslang /Ideps\spirv-cross ^
  /I%S% /I%S%\core /I%S%\ui /I%S%\gfx /I%S%\modules /I%S%\modules\hud
rem Client version shown in the menu (same version.txt the launcher and releases use).
set CLAWZ_VERSION=dev
if exist ..\version.txt set /p CLAWZ_VERSION=<..\version.txt
rem "build.bat dev" = development build: adds the clawz.page / clawz.shot debug channel (menu control,
rem screenshots, debug commands) and the render profiler. Anything able to write the game's AC\Temp folder
rem could drive the client through them, so the default build (release.bat) leaves
rem them out entirely.
set CLAWZ_DEFS=
if /i "%~1"=="dev" set CLAWZ_DEFS=/DCLAWZ_DEV
rem glslang + SPIRV-Cross (shader pack loader), built once into obj\shadertools.lib.
if not exist obj\shadertools.lib call "%~dp0build_shaderlibs.bat" || exit /b 1
rem ImGui and MinHook never change: compiled once into obj\deps.lib (delete it to rebuild).
if not exist obj\deps.lib (
  if not exist obj\deps mkdir obj\deps
  cl /nologo /DD3DCompile=ClawzCompile /c /O2 /MT /EHsc /std:c++20 /utf-8 /DNDEBUG /DNOMINMAX /DIMGUI_DEFINE_MATH_OPERATORS /W3 /MP6 /I%IMGUI% /I%IMGUI%\backends /I%MH%\include /Foobj\deps\ ^
    %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp %IMGUI%\backends\imgui_impl_dx11.cpp ^
    %MH%\src\buffer.c %MH%\src\hook.c %MH%\src\trampoline.c %MH%\src\hde\hde64.c || exit /b 1
  lib /nologo /OUT:obj\deps.lib obj\deps\*.obj || exit /b 1
)
rem The shared code's shaders are compiled here; this version's own ones and shader packs still use Windows' D3DCOMPILER_47.dll.
call ..\..\shared\shaders.bat %S%\gfx\backdrop.hlsl obj\shaders vs:vs_4_0 psDown:ps_4_0 psBlur:ps_4_0 psComposite:ps_4_0 || exit /b 1
call ..\..\shared\shaders.bat %S%\gfx\imgui_vs.hlsl obj\shaders main:vs_4_0 || exit /b 1
call ..\..\shared\shaders.bat %S%\gfx\imgui_ps.hlsl obj\shaders main:ps_4_0 || exit /b 1
rem Embedded resources (built-in skybox images), linked into the DLL.
rc /nologo /fo obj\clawz.res src\clawz.rc || exit /b 1

cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DNDEBUG /DNOMINMAX /DIMGUI_DEFINE_MATH_OPERATORS /DCLAWZ_VERSION=\"%CLAWZ_VERSION%\" %CLAWZ_DEFS% /W3 /MP6 /LD ^
  /I%IMGUI% /I%IMGUI%\backends /I%MH%\include %SRCDIRS% /Foobj\ ^
  src\*.cpp src\core\*.cpp src\game\*.cpp src\gfx\*.cpp src\ui\*.cpp src\modules\*.cpp ^
  src\modules\hud\*.cpp src\modules\render\*.cpp src\modules\player\*.cpp src\modules\world\*.cpp src\modules\movement\*.cpp src\shaderpack\*.cpp ^
  %S%\core\*.cpp %S%\ui\*.cpp %S%\gfx\*.cpp %S%\modules\*.cpp %S%\modules\hud\*.cpp %S%\modules\player\*.cpp %S%\modules\world\*.cpp ^
  obj\deps.lib obj\clawz.res obj\shadertools.lib /link /OUT:obj\Clawz115.dll d3d11.lib dxgi.lib d3dcompiler.lib user32.lib runtimeobject.lib ole32.lib windowscodecs.lib winhttp.lib bcrypt.lib
if errorlevel 1 exit /b 1
rem Linked to obj first, so a failed build keeps the last working DLL.
move /Y obj\Clawz115.dll ..\bin\Clawz115.dll >nul || exit /b 1
if defined CLAWZ_DEFS (echo Dev build: debug channel and profiler included) else (echo Release build: no debug channel)

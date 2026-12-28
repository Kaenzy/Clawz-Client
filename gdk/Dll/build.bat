@echo off
rem Clawz for the GDK versions of Minecraft Bedrock: build.bat <version> <dll name> [dev^|host] -> <version>\bin\<dll name>.dll
rem (called by the build.bat in a version's Dll folder). "dev" adds the clawz.page / clawz.shot debug channel (CLAWZ_DEV). "host" is
rem that build for the test host, a D3D12 program shaped like the game (gdk\tools\hosttest.cpp): <dll name>-host.dll.
rem The code is in gdk\Dll\src and shared\src; <version>\Dll\src holds what is different: offsets.h, sigs.h, build.h, gameversion.h.
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
set V=..\..\%~1
if not exist %V%\Dll\src\offsets.h echo unknown version "%~1" & exit /b 1
set O=%V%\Dll\obj
if not exist %O% mkdir %O%
if not exist %V%\bin mkdir %V%\bin

rem Shared with the other versions: menu, settings framework, common modules, fonts, ImGui and MinHook.
set S=..\..\shared\src
set IMGUI=..\..\shared\deps\imgui
set MH=..\..\shared\deps\minhook
rem Each source folder is an include path (headers are included by name); new .cpp files in these
rem folders are compiled automatically. File names must be unique across folders (one obj folder).
set SRCDIRS=/I%O%\shaders /I%V%\Dll\src /Isrc /Isrc\core /Isrc\game /Isrc\gfx /Isrc\ui /Isrc\modules /Isrc\modules\hud /Isrc\modules\movement /Isrc\modules\hive ^
  /I%S% /I%S%\core /I%S%\ui /I%S%\gfx /I%S%\modules /I%S%\modules\hud
set CLAWZ_VERSION=dev
if exist %V%\version.txt set /p CLAWZ_VERSION=<%V%\version.txt
set DEV=
if /i "%~3"=="dev" set DEV=/DCLAWZ_DEV
set OUT=%~2
set OBJ=%O%
if /i "%~3"=="host" (
  set DEV=/DCLAWZ_DEV /DCLAWZ_HOST
  set OUT=%~2-host
  set OBJ=%O%\host
  if not exist %O%\host mkdir %O%\host
)
rem Shaders are compiled here, not in the game: no dependency on Windows' D3DCOMPILER_47.dll.
call ..\..\shared\shaders.bat %S%\gfx\backdrop.hlsl %O%\shaders vs:vs_4_0 psDown:ps_4_0 psBlur:ps_4_0 psComposite:ps_4_0 || exit /b 1
call ..\..\shared\shaders.bat %S%\gfx\imgui_vs.hlsl %O%\shaders main:vs_4_0 || exit /b 1
call ..\..\shared\shaders.bat %S%\gfx\imgui_ps.hlsl %O%\shaders main:ps_4_0 || exit /b 1
call ..\..\shared\shaders.bat src\gfx\blur.hlsl %O%\shaders vs:vs_4_0 psCopy:ps_4_0 psSaturate:ps_4_0 psCamera:ps_4_0 psNatural:ps_4_0 psMask:ps_4_0 psDepthMs:ps_4_1 psDepthOne:ps_4_0 || exit /b 1
call ..\..\shared\shaders.bat src\gfx\doll.hlsl %O%\shaders vs:vs_4_1 ps:ps_4_1 vsFull:vs_4_1 psResolve:ps_4_1 || exit /b 1
rc /nologo /fo %O%\clawz.res src\clawz.rc || exit /b 1

set CFLAGS=/nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DNDEBUG /DNOMINMAX /DIMGUI_DEFINE_MATH_OPERATORS /W3 /MP /I%IMGUI% /I%IMGUI%\backends /I%MH%\include /Ideps\entt

rem Third-party code never changes: compiled once per version into its obj\deps.lib (delete it to rebuild).
if not exist %O%\deps.lib (
  if not exist %O%\deps mkdir %O%\deps
  cl %CFLAGS% /DD3DCompile=ClawzCompile /c /Fo%O%\deps\ %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp ^
    %IMGUI%\backends\imgui_impl_dx11.cpp %MH%\src\buffer.c %MH%\src\hook.c %MH%\src\trampoline.c %MH%\src\hde\hde64.c || exit /b 1
  lib /nologo /OUT:%O%\deps.lib %O%\deps\*.obj || exit /b 1
)

cl %CFLAGS% %DEV% /DCLAWZ_VERSION=\"%CLAWZ_VERSION%\" /LD %SRCDIRS% /Fo%OBJ%\ ^
  src\*.cpp src\core\*.cpp src\game\*.cpp src\gfx\*.cpp src\ui\*.cpp src\modules\*.cpp ^
  src\modules\hud\*.cpp src\modules\render\*.cpp src\modules\player\*.cpp src\modules\world\*.cpp src\modules\movement\*.cpp src\modules\hive\*.cpp ^
  %S%\core\*.cpp %S%\ui\*.cpp %S%\gfx\*.cpp %S%\modules\*.cpp %S%\modules\hud\*.cpp %S%\modules\player\*.cpp %S%\modules\world\*.cpp ^
  %O%\deps.lib %O%\clawz.res /link /MAP:%V%\bin\%OUT%.map /OUT:%V%\bin\%OUT%.dll d3d11.lib dxgi.lib user32.lib ole32.lib windowscodecs.lib

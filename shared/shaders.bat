@echo off
rem shaders.bat <hlsl file> <folder> <entry>:<profile>...  -> <folder>\<file>_<entry>.h with the compiled shader (called by the build.bats).
rem Done when building, so that the client doesn't need Windows' D3DCOMPILER_47.dll.
if not exist "%~2" mkdir "%~2"
set "HLSL=%~1" & set "NAME=%~n1" & set "TO=%~2"
:next
if "%~3"=="" exit /b 0
for /f "tokens=1,2 delims=:" %%a in ("%~3") do (
  if "%%a"=="main" (fxc /nologo /T %%b /E main /Vn %NAME% /Fh "%TO%\%NAME%.h" "%HLSL%" >nul || exit /b 1
  ) else (fxc /nologo /O3 /T %%b /E %%a /Vn %NAME%_%%a /Fh "%TO%\%NAME%_%%a.h" "%HLSL%" >nul || exit /b 1)
)
shift /3
goto next

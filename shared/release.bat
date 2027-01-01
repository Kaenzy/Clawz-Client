@echo off
rem release.bat          -> release\: Clawz.exe (the launcher), every client as a DLL and clients.json (the list the launcher
rem                         reads). These files together are a GitHub release; release.bat <tag> sets the tag in clients.json.
rem release.bat 1.1.5    -> 1.1.5\release\Clawz-1.1.5.exe: the launcher with only that client inside, works offline.
rem Nothing is uploaded. Clawz.exe needs the .NET Desktop Runtime 8 or newer on the PC it runs on.
setlocal enabledelayedexpansion
cd /d "%~dp0.." || exit /b 1
set "ONLY="
if not "%~1"=="" if exist "%~1\client.json" set "ONLY=%~1"
set "LIST="
if defined ONLY (set "LIST=%ONLY%" & set "OUT=%ONLY%\release" & set "EXE=Clawz-%ONLY%.exe") else (
  set "OUT=release" & set "EXE=Clawz.exe"
  for /d %%d in (*) do if exist "%%d\client.json" set "LIST=!LIST! %%d"
)
for %%v in (%LIST%) do (
  echo Building %%v
  set "BUILD=%%v\Dll\build.bat"
  if not exist "!BUILD!" if exist "%%v\Dll\src\gameversion.h" (
    for /f %%n in ('python -E -c "import json; print(json.load(open('%%v/client.json'))['name'])"') do set "BUILD=gdk\Dll\build.bat %%v %%n"
  )
  cmd /c !BUILD! > %%v\Dll\build.log 2>&1 || (type %%v\Dll\build.log & echo BUILD FAILED: %%v & exit /b 1)
)
if exist "%OUT%\publish" rmdir /s /q "%OUT%\publish"
dotnet publish shared\Launcher\ClawzLauncher.csproj -c Release -p:PublishSingleFile=true -p:DebugType=none "-p:Only=%ONLY%" -o "%OUT%\publish" --nologo -v q || exit /b 1
copy /y "%OUT%\publish\ClawzLauncher.exe" "%OUT%\%EXE%" >nul || exit /b 1
rmdir /s /q "%OUT%\publish"
if not defined ONLY (python -E shared\clients.py "%~1" || exit /b 1)
echo %OUT%\%EXE%

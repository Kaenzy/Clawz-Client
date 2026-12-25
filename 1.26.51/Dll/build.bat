@echo off
rem Clawz for 1.26.51.1 -> bin\Clawz126.dll. "dev" / "host": see gdk\Dll\build.bat.
call "%~dp0..\..\gdk\Dll\build.bat" 1.26.51 Clawz126 %1

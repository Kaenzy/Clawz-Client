@echo off
rem Clawz for 1.26.71.1 -> bin\Clawz12671.dll. "dev" / "host": see gdk\Dll\build.bat.
call "%~dp0..\..\gdk\Dll\build.bat" 1.26.71 Clawz12671 %1

@echo off
rem Clawz for 1.26.70.3 -> bin\Clawz12670.dll. "dev" / "host": see gdk\Dll\build.bat.
call "%~dp0..\..\gdk\Dll\build.bat" 1.26.70 Clawz12670 %1

@echo off
rem Starts the launcher built by release.bat with the clients in release\ instead of the ones on GitHub.
start "" "%~dp0..\release\Clawz.exe" --release "%~dp0..\release"

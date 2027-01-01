@echo off
rem The dedicated server: rooms of up to eight players. Others connect to this PC's address on UDP 52140
rem (forward that port on the router to play over the internet). Close this window to stop it.
cd /d "%~dp0"
nsmbw-server.exe --port 52140
pause

@echo off
cd /d "%~dp0"
set "WEB_PORT=8081"
start "C++ Edge Core Server" cmd /k "bin\edge_server.exe %WEB_PORT% 9000"
timeout /t 1 /nobreak >nul
start "C++ 10-Tool SECS/GEM Simulator" cmd /k "bin\simulator.exe 127.0.0.1 9000"
timeout /t 1 /nobreak >nul
start "" "http://localhost:%WEB_PORT%"

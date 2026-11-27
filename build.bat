@echo off
setlocal

set "VC_ROOT=C:\Program Files\Microsoft Visual Studio\2022\Professional\SDK\ScopeCppSDK\vc15"
set "PATH=%VC_ROOT%\VC\bin;%PATH%"
set "INCLUDE=%VC_ROOT%\VC\include;%VC_ROOT%\SDK\include\ucrt;%VC_ROOT%\SDK\include\um;%VC_ROOT%\SDK\include\shared"
set "LIB=%VC_ROOT%\VC\lib;%VC_ROOT%\SDK\lib"

if not exist "%~dp0bin" mkdir "%~dp0bin"

echo [1/2] Building C++ Edge Core Server (edge_server.exe)...
cl.exe /nologo /EHsc /MT /std:c++17 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS ^
  /I"%~dp0backend\include" ^
  "%~dp0backend\src\edge_server.cpp" ^
  "%~dp0backend\src\fdc_engine.cpp" ^
  "%~dp0backend\src\ws_http_server.cpp" ^
  /Fe:"%~dp0bin\edge_server.exe" ^
  /Fo:"%~dp0bin\\" ^
  /link ws2_32.lib
if errorlevel 1 exit /b 1

echo [2/2] Building C++ 10-Tool SECS/GEM Simulator (simulator.exe)...
cl.exe /nologo /EHsc /MT /std:c++17 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS ^
  /I"%~dp0backend\include" ^
  "%~dp0backend\src\simulator.cpp" ^
  /Fe:"%~dp0bin\simulator.exe" ^
  /Fo:"%~dp0bin\\" ^
  /link ws2_32.lib
if errorlevel 1 exit /b 1

echo Build succeeded! Binaries in %~dp0bin\

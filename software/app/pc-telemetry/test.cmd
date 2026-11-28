@echo off
setlocal
where cl.exe >nul 2>nul || (
  echo Run test.cmd in the x64 Native Tools Command Prompt for Visual Studio.
  exit /b 1
)
set "out=%~dp0..\..\..\build\pc-telemetry-tests"
if not exist "%out%" mkdir "%out%" || exit /b 1
pushd "%out%" || exit /b 1
cl /nologo /std:c17 /utf-8 /W4 /WX /O2 /MT "%~dp0sit_bclk.c" "%~dp0sit_bclk_test.c" /Fe:sit_bclk_test.exe
if not errorlevel 1 sit_bclk_test.exe
set "result=%errorlevel%"
popd
exit /b %result%

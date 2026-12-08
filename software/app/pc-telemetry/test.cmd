@echo off
setlocal
where cl.exe >nul 2>nul || (
  echo Run test.cmd in the x64 Native Tools Command Prompt for Visual Studio.
  exit /b 1
)
set "out=%~dp0..\..\..\build\pc-telemetry-tests"
if not exist "%out%" mkdir "%out%" || exit /b 1
pushd "%out%" || exit /b 1
cl /nologo /std:c17 /utf-8 /W4 /WX /O2 /MT "%~dp0sit_bclk.c" "%~dp0bclk_auto.c" ^
  "%~dp0sit_bclk_test.c" /Fe:sit_bclk_test.exe
if not errorlevel 1 sit_bclk_test.exe
if not errorlevel 1 call :run_existing
if not errorlevel 1 call :run_llm
set "result=%errorlevel%"
popd
exit /b %result%

:run_existing
cl /nologo /std:c17 /utf-8 /W4 /WX /O2 /MT /Gy /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%~dp0..\dashboard\lvgl\third_party\cjson" ^
  "%~dp0test_existing.c" "%~dp0host_agent.c" "%~dp0host_eject.c" "%~dp0companion_ui.c" ^
  "%~dp0usb_update.c" "%~dp0..\dashboard\lvgl\third_party\cjson\cJSON.c" ^
  /Fe:telemetry_protocol_test.exe /link /OPT:REF user32.lib gdi32.lib shell32.lib ^
  advapi32.lib hid.lib setupapi.lib cfgmgr32.lib shcore.lib wtsapi32.lib bcrypt.lib comctl32.lib winusb.lib
if errorlevel 1 exit /b 1
telemetry_protocol_test.exe
exit /b %errorlevel%

:run_llm
cl /nologo /std:c17 /utf-8 /W4 /WX /O2 /MT /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%~dp0..\dashboard\lvgl\third_party\cjson" "%~dp0local_llm_test.c" "%~dp0local_llm.c" ^
  "%~dp0..\dashboard\lvgl\third_party\cjson\cJSON.c" /Fe:local_llm_test.exe /link winhttp.lib advapi32.lib
if errorlevel 1 exit /b 1
local_llm_test.exe
exit /b %errorlevel%

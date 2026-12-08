@echo off
setlocal
where cl.exe >nul 2>nul || (
  echo Run build.cmd in the x64 Native Tools Command Prompt for Visual Studio.
  exit /b 1
)
set "out=%~dp0..\..\..\build\pc-telemetry"
if not exist "%out%" mkdir "%out%" || exit /b 1
pushd "%out%" || exit /b 1
cl /nologo /c /std:c++20 /utf-8 /EHsc /permissive- /W4 /WX /O2 /MT /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%~dp0..\dashboard\lvgl\third_party\cjson" "%~dp0media.cpp" /Fo:media.obj
if errorlevel 1 (
  popd
  exit /b 1
)
cl /nologo /std:c17 /utf-8 /W4 /WX /O2 /MT /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%~dp0..\dashboard\lvgl\third_party\cjson" ^
  "%~dp0main.c" "%~dp0metrics.c" "%~dp0sources.c" "%~dp0pawn.c" "%~dp0hotspot.c" ^
  "%~dp0ryzen.c" "%~dp0bclk.c" "%~dp0ddr5.c" "%~dp0radeon.c" "%~dp0usb.c" ^
  "%~dp0sit_bclk.c" "%~dp0sit_bclk_win.c" ^
  "%~dp0bclk_auto.c" "%~dp0bclk_control.c" "%~dp0bclk_ui.c" ^
  "%~dp0host_agent.c" "%~dp0host_eject.c" "%~dp0companion_ui.c" "%~dp0usb_update.c" "%~dp0usb_update_ui.c" ^
  "%~dp0ai_quota.c" "%~dp0applications.c" "%~dp0companion_cards.c" "%~dp0local_llm.c" media.obj ^
  "%~dp0..\dashboard\lvgl\third_party\cjson\cJSON.c" ^
  /Fe:KVMPanelTelemetry.exe /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib shell32.lib ^
  advapi32.lib iphlpapi.lib pdh.lib hid.lib setupapi.lib wlanapi.lib cfgmgr32.lib shcore.lib wtsapi32.lib windowsapp.lib ole32.lib ^
  bcrypt.lib comctl32.lib comdlg32.lib winusb.lib winhttp.lib
set "result=%errorlevel%"
popd
exit /b %result%

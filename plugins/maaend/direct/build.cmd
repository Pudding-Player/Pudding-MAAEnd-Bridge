@echo off
setlocal
for %%I in ("%~dp0..\..\..") do set "ROOT=%%~fI"
set "TEMP=%ROOT%\target\tmp"
if defined PUDDING_BUILD_TMP set "TEMP=%PUDDING_BUILD_TMP%"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "OUT=%ROOT%\target\bridge\maaend"
if defined PUDDING_BUILD_OUTPUT set "OUT=%PUDDING_BUILD_OUTPUT%"
if not exist "%TEMP%" mkdir "%TEMP%"
if not exist "%OUT%" mkdir "%OUT%"
if not defined VCToolsInstallDir (
  for /f "usebackq delims=" %%V in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%V\VC\Auxiliary\Build\vcvars64.bat" >nul
)
if not defined VCToolsInstallDir exit /b 1
set "SDKROOT=%WindowsSdkDir%"
if not exist "%SDKROOT%\Include" set "SDKROOT=%ProgramFiles(x86)%\Windows Kits\10"
set "SDKVERSION="
for /f "delims=" %%S in ('dir /b /ad /o-n "%SDKROOT%\Include"') do (
  if not defined SDKVERSION if exist "%SDKROOT%\Include\%%S\um\windows.h" if exist "%SDKROOT%\Lib\%%S\um\x64\windowsapp.lib" set "SDKVERSION=%%S"
)
if not defined SDKVERSION exit /b 1
set "INCLUDE=%VCToolsInstallDir%include;%SDKROOT%\Include\%SDKVERSION%\ucrt;%SDKROOT%\Include\%SDKVERSION%\shared;%SDKROOT%\Include\%SDKVERSION%\um;%SDKROOT%\Include\%SDKVERSION%\winrt;%SDKROOT%\Include\%SDKVERSION%\cppwinrt"
set "LIB=%VCToolsInstallDir%lib\x64;%SDKROOT%\Lib\%SDKVERSION%\ucrt\x64;%SDKROOT%\Lib\%SDKVERSION%\um\x64"
"%VCToolsInstallDir%bin\Hostx64\x64\cl.exe" /nologo /utf-8 /std:c++20 /EHsc /W3 /guard:cf /DWINRT_LEAN_AND_MEAN /O2 /MT "%~dp0main.cpp" /Fo"%TEMP%\pudding-maaend-direct.obj" /Fe"%OUT%\pudding-maaend-direct.exe" /link /INCREMENTAL:NO windowsapp.lib winhttp.lib bcrypt.lib iphlpapi.lib
exit /b %errorlevel%

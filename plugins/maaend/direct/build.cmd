@echo off
setlocal
for %%I in ("%~dp0..\..\..") do set "ROOT=%%~fI"
set "TEMP=%ROOT%\target\tmp"
if defined PUDDING_BUILD_TMP set "TEMP=%PUDDING_BUILD_TMP%"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "OUT=%ROOT%\target\direct"
if defined PUDDING_BUILD_OUTPUT set "OUT=%PUDDING_BUILD_OUTPUT%"
if not exist "%TEMP%" mkdir "%TEMP%"
if not exist "%OUT%" mkdir "%OUT%"
if not defined VCToolsInstallDir (
  for /f "usebackq delims=" %%V in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%V\VC\Auxiliary\Build\vcvars64.bat" >nul
)
if not defined VCToolsInstallDir exit /b 1
cl /nologo /utf-8 /std:c++20 /EHsc /W3 /guard:cf /DWINRT_LEAN_AND_MEAN /O2 /MT "%~dp0main.cpp" /Fo"%TEMP%\pudding-maaend-direct.obj" /Fe"%OUT%\pudding-maaend-direct.exe" /link /INCREMENTAL:NO windowsapp.lib winhttp.lib bcrypt.lib
exit /b %errorlevel%

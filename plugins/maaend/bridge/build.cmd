@echo off
setlocal enabledelayedexpansion

rem MaaEnd native bridge build script.
rem   default    : maaend-bridge.exe (diagnostic HTTP server), maaend_bridge.dll
rem                (injected host runtime bridge), maaend_injector.exe and tests
rem   build.cmd --production : build products and the direct stdio provider only
rem   build.cmd --test : only maaend-bridge-tests.exe (pure core header + fake
rem                transport; links neither WinHTTP nor WinSock, never launches
rem                or loads any target software)
rem Output goes to <repo>\target\bridge\maaend.
rem NOTE: keep this file ASCII-only. cmd.exe reads .cmd in the OEM codepage and
rem non-ASCII text corrupts command parsing on non-UTF8 locales.

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
for %%I in ("%ROOT%\..\..\..") do set "REPO=%%~fI"
rem Standalone layout guard: without .git or Cargo.toml at the computed repo root,
rem build into this bridge directory instead (repo split preparation).
if not exist "%REPO%\.git" if not exist "%REPO%\Cargo.toml" set "REPO=%ROOT%"
set "OUT=%REPO%\target\bridge\maaend"
if defined PUDDING_BUILD_OUTPUT set "OUT=%PUDDING_BUILD_OUTPUT%"
set "TEMP=%REPO%\target\tmp"
if defined PUDDING_BUILD_TMP set "TEMP=%PUDDING_BUILD_TMP%"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
if not exist "%TEMP%" mkdir "%TEMP%"
if errorlevel 1 exit /b 1
if not exist "%OUT%" mkdir "%OUT%"
if errorlevel 1 exit /b 1

if exist "%REPO%\scripts\generate-adapter-disclosure.mjs" (
  call pnpm exec node "%REPO%\scripts\generate-adapter-disclosure.mjs" --plugin=maaend
  if errorlevel 1 exit /b 1
)

set "BUILD_TEST_ONLY=0"
if /i "%~1"=="--test" set "BUILD_TEST_ONLY=1"

echo [1/3] Locating MSVC...
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%P in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if not defined VCVARS if exist "%%P\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%P\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  for %%P in (
    "E:\Programs\Mincrosoft\VisualStudio\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
  ) do (
    if not defined VCVARS if exist %%P set "VCVARS=%%~P"
  )
)
if not defined VCVARS (
  echo    vcvars64.bat not found. Install VS 2022 or Build Tools with the C++ workload.
  exit /b 1
)
echo    %VCVARS%
call "%VCVARS%" >nul
if errorlevel 1 (
  echo    vcvars64 initialization failed.
  exit /b 1
)

rem vcvars can miss a separately installed Windows SDK.
if not exist "!WindowsSdkDir!Include\!WindowsSDKVersion!um\winsock2.h" (
  set "KITS=%ProgramFiles(x86)%\Windows Kits\10"
  set "SDK="
  for /f "delims=" %%V in ('dir /b /ad /o-n "!KITS!\Include\10.*" 2^>nul') do (
    if not defined SDK if exist "!KITS!\Include\%%V\cppwinrt\winrt\Windows.Data.Json.h" if exist "!KITS!\Lib\%%V\um\x64\windowsapp.lib" if exist "!KITS!\Lib\%%V\ucrt\x64\ucrt.lib" set "SDK=%%V"
  )
  if not defined SDK (
    echo Windows SDK with C++/WinRT headers not found. 1>&2
    exit /b 1
  )
  for %%D in (ucrt shared um winrt cppwinrt) do set "INCLUDE=!INCLUDE!;!KITS!\Include\!SDK!\%%D"
  set "LIB=!LIB!;!KITS!\Lib\!SDK!\um\x64;!KITS!\Lib\!SDK!\ucrt\x64"
  set "PATH=!KITS!\bin\!SDK!\x64;!PATH!"
)

set "COMMON=/nologo /utf-8 /std:c++20 /EHsc /W3 /guard:cf /DWINRT_LEAN_AND_MEAN"

if "%BUILD_TEST_ONLY%"=="1" goto tests

echo [2/5] Building maaend-bridge.exe ...
cl %COMMON% /O2 /MT "%ROOT%\maaend-bridge.cpp" /Fo"%OUT%\\" /Fe"%OUT%\maaend-bridge.exe" /link /INCREMENTAL:NO windowsapp.lib winhttp.lib ws2_32.lib bcrypt.lib
if errorlevel 1 (
  echo    maaend-bridge.exe build failed.
  exit /b 1
)

echo [3/5] Building maaend_bridge.dll ...
cl %COMMON% /O2 /MT "%ROOT%\dll_entry.cpp" /Fo"%OUT%\\" /Fe"%OUT%\maaend_bridge.dll" /link /DLL /INCREMENTAL:NO windowsapp.lib ws2_32.lib bcrypt.lib advapi32.lib winhttp.lib comctl32.lib ole32.lib user32.lib gdi32.lib shell32.lib
if errorlevel 1 (
  echo    maaend_bridge.dll build failed.
  exit /b 1
)

echo [4/5] Building maaend_injector.exe ...
cl %COMMON% /O2 /MT "%ROOT%\injector.cpp" /Fo"%OUT%\\" /Fe"%OUT%\maaend_injector.exe" /link /INCREMENTAL:NO winhttp.lib
if errorlevel 1 (
  echo    maaend_injector.exe build failed.
  exit /b 1
)

if /i "%~1"=="--production" (
  echo [5/5] Building direct provider ...
  call "%~dp0..\direct\build.cmd"
  exit /b !errorlevel!
)
goto tests

:tests
echo [5/5] Building maaend-bridge-tests.exe ...
rem Tests include only the pure core header with an in-process fake transport:
rem no WinHTTP, no WinSock, no process or input APIs.
cl %COMMON% /O2 /MT "%ROOT%\tests.cpp" /Fo"%OUT%\\" /Fe"%OUT%\maaend-bridge-tests.exe" /link /INCREMENTAL:NO windowsapp.lib bcrypt.lib
if errorlevel 1 (
  echo    maaend-bridge-tests.exe build failed.
  exit /b 1
)

echo.
echo Build complete: %OUT%
dir /b "%OUT%"
endlocal

@echo off
setlocal EnableExtensions
title OpenCode Launcher - Build
set "ROOT=%~dp0"
set "MSBUILD="
set "GO="

REM ---------------------------------------------------------------------------
REM wireproxy. The launcher embeds bin\wireproxy\wireproxy.exe as a resource.
REM No binary is tracked: build.bat compiles it from the wireproxy git submodule
REM at third_party\wireproxy (pinned to v1.1.3). Go is downloaded once if it is
REM missing. If a binary from an earlier build is already there, it is reused.
REM ---------------------------------------------------------------------------
set "WIREPROXY_SRC=%ROOT%third_party\wireproxy"
set "WIREPROXY_OUT=%ROOT%bin\wireproxy\wireproxy.exe"
set "WIREPROXY_VERSION=v1.1.3"

if not exist "%WIREPROXY_SRC%\go.mod" (
  echo.
  if exist "%ROOT%.git" (
    echo [1/3] Initialising the wireproxy submodule...
    git -C "%ROOT%." submodule update --init --recursive third_party\wireproxy
  )
  if not exist "%WIREPROXY_SRC%\go.mod" (
    echo [1/3] Fetching wireproxy v1.1.3...
    if exist "%WIREPROXY_SRC%" rmdir /s /q "%WIREPROXY_SRC%"
    git clone --depth 1 --branch v1.1.3 https://github.com/windtf/wireproxy.git "%WIREPROXY_SRC%"
    if errorlevel 1 (
      echo.
      echo [ERROR] Could not fetch the wireproxy source.
      echo Clone it manually with:
      echo   git clone --branch v1.1.3 https://github.com/windtf/wireproxy.git third_party\wireproxy
      echo Or drop a prebuilt binary at:
      echo   %WIREPROXY_OUT%
      echo.
      if /i not "%~1"=="/nopause" pause
      exit /b 1
    )
  )
)

if exist "%WIREPROXY_OUT%" (
  echo.
  echo [1/3] Using the existing wireproxy binary:
  echo       %WIREPROXY_OUT%
  goto :wireproxy_ready
)

set "GO_VERSION=1.27.4"
set "GO_SHA256=178ab98950ac69ab25069307dc6ade79f3816e414cce95b4da166a115cde1e7e"
set "GO_DIR=%ROOT%tools\go"
REM Defined outside the block below: %VAR% inside "( ... )" is expanded before
REM the block runs, so a variable first set in the same block is still empty.
set "GO_ZIP=%TEMP%\go%GO_VERSION%.windows-amd64.zip"

where go >nul 2>nul
if not errorlevel 1 set "GO=go"
if not defined GO if exist "%GO_DIR%\bin\go.exe" set "GO=%GO_DIR%\bin\go.exe"

if not defined GO (
  echo.
  echo [1/3] Go %GO_VERSION% not found. Downloading it once...
  if not exist "%ROOT%tools" mkdir "%ROOT%tools"

  powershell -NoProfile -ExecutionPolicy Bypass -Command ^
    "$ErrorActionPreference='Stop';" ^
    "Invoke-WebRequest -UseBasicParsing -Uri 'https://go.dev/dl/go%GO_VERSION%.windows-amd64.zip' -OutFile '%GO_ZIP%';" ^
    "$h=(Get-FileHash -Algorithm SHA256 '%GO_ZIP%').Hash.ToLower();" ^
    "if($h -ne '%GO_SHA256%'){ Write-Error ('Go checksum mismatch: ' + $h); exit 1 }"
  if errorlevel 1 (
    echo.
    echo [ERROR] Could not download a verified Go toolchain.
    echo Download it manually from https://go.dev/dl/ and extract it to:
    echo   %GO_DIR%
    echo.
    if /i not "%~1"=="/nopause" pause
    exit /b 1
  )

  if exist "%GO_DIR%" rmdir /s /q "%GO_DIR%"
  tar.exe -xf "%GO_ZIP%" -C "%ROOT%tools" 2>nul
  if not exist "%GO_DIR%\bin\go.exe" (
    powershell -NoProfile -ExecutionPolicy Bypass -Command ^
      "Expand-Archive -LiteralPath '%GO_ZIP%' -DestinationPath '%ROOT%tools' -Force"
  )
  del /q "%GO_ZIP%" >nul 2>nul
  if not exist "%GO_DIR%\bin\go.exe" (
    echo [ERROR] Go extraction failed.
    if /i not "%~1"=="/nopause" pause
    exit /b 1
  )
  set "GO=%GO_DIR%\bin\go.exe"
)

if not exist "%WIREPROXY_SRC%\go.mod" (
  echo.
  echo [ERROR] WireProxy source is missing:
  echo   %WIREPROXY_SRC%
  echo Initialise the submodule from the repository root with:
  echo   git submodule update --init --recursive
  echo Or clone with:
  echo   git clone --recurse-submodules https://gitlab.com/boredcommunity/opencode-launcher.git
  echo Alternatively, drop a prebuilt binary at:
  echo   %WIREPROXY_OUT%
  echo.
  if /i not "%~1"=="/nopause" pause
  exit /b 1
)

for /f "delims=" %%V in ('git -C "%WIREPROXY_SRC%" describe --tags --always 2^>nul') do set "WIREPROXY_VERSION=%%V"

echo.
echo [1/3] Building wireproxy from source...
echo       %GO%
echo       %WIREPROXY_SRC%  (%WIREPROXY_VERSION%)
echo.

if not exist "%ROOT%bin\wireproxy" mkdir "%ROOT%bin\wireproxy"

set "CGO_ENABLED=0"
if not exist "%WIREPROXY_SRC%\vendor" (
  echo       vendor\ not found, resolving modules over the network...
  "%GO%" -C "%WIREPROXY_SRC%" mod vendor
  if errorlevel 1 goto :wireproxy_failed
)
"%GO%" -C "%WIREPROXY_SRC%" build -mod=vendor -trimpath -ldflags "-s -w -X main.version=%WIREPROXY_VERSION%" -o "%WIREPROXY_OUT%" .\cmd\wireproxy
if errorlevel 1 goto :wireproxy_failed
if not exist "%WIREPROXY_OUT%" goto :wireproxy_failed

:wireproxy_ready
REM ---------------------------------------------------------------------------
REM Launcher (embeds the freshly built or prebuilt wireproxy).
REM ---------------------------------------------------------------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "delims=" %%M in ('"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe 2^>nul') do (
    if not defined MSBUILD set "MSBUILD=%%M"
  )
)

if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\18\Insiders\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\18\Insiders\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\18\Professional\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\18\Professional\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\18\Enterprise\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\18\Enterprise\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe"
if not defined MSBUILD if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\MSBuild\Current\Bin\MSBuild.exe" set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\MSBuild\Current\Bin\MSBuild.exe"

if not defined MSBUILD (
  echo.
  echo [ERROR] MSBuild was not found.
  echo Install "Desktop development with C++" from the Visual Studio Installer.
  echo.
  if /i not "%~1"=="/nopause" pause
  exit /b 1
)

echo.
echo [2/3] Building the launcher (Release x64)...
echo       %MSBUILD%
echo.

REM Force the resource compiler to re-run so the freshly built wireproxy.exe
REM (and not a stale .res) is embedded into the launcher.
if exist "%ROOT%obj\x64\Release\resources.res" del /q "%ROOT%obj\x64\Release\resources.res" >nul 2>nul

set "TOOLSET_ARG="
echo "%MSBUILD%" | findstr /i "\\2022\\" >nul
if not errorlevel 1 set "TOOLSET_ARG=/p:PlatformToolset=v143"

"%MSBUILD%" "%ROOT%OpenCodeLauncher.vcxproj" /m /p:Configuration=Release /p:Platform=x64 %TOOLSET_ARG% /v:minimal
if errorlevel 1 (
  echo.
  echo [ERROR] Build failed.
  echo.
  if /i not "%~1"=="/nopause" pause
  exit /b 1
)

echo [3/3] Build complete.
echo.
echo Output (nothing is copied elsewhere):
echo   %ROOT%bin\x64\Release\OpenCodeLauncher.exe
echo.
echo Embedded from:
echo   %WIREPROXY_OUT%
echo.
if /i not "%~1"=="/nopause" pause
exit /b 0

:wireproxy_failed
echo.
echo [ERROR] wireproxy build failed.
echo.
if /i not "%~1"=="/nopause" pause
exit /b 1

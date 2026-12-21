@echo off
REM Build cesium-native for UE 5.3 with Visual Studio 2026 + v143 (MSVC 14.34) toolset.
REM ASCII only on purpose: the file is UTF-8 and cmd.exe would garble non-ASCII text.
setlocal enabledelayedexpansion

REM ==== overridable by environment variables ====
REM #region das
if not defined UE_ROOT set "UE_ROOT=C:\soft\UE532LocalBuilds_20260226\Engine\Windows"
REM #endregion
if not defined EZVCPKG_BASEDIR set "EZVCPKG_BASEDIR=D:/.ezvcpkg-vcpkg"

REM VS2026 generator + v143 (14.34.31933): same MSVC toolset UE 5.3 uses.
set "GENERATOR=Visual Studio 18 2026"
REM #region das
set "MSVC_TOOLSET_VERSION=14.34.31933"
set "TOOLSET=v143,version=%MSVC_TOOLSET_VERSION%,host=x64"
set "BUILD_DIR=%~dp0build-vs2026"
set "SCRIPT_NAME=%~nx0"
if defined CESIUM_VS2026_PIN_MSVC (
    set "BUILD_DIR=%~dp0build-vs2026-143"
    set "SCRIPT_NAME=build-vs2026-143.bat"
)
REM #endregion
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"

if /i "%~1"=="help"      goto :help
if /i "%~1"=="clean"     goto :clean
if /i "%~1"=="configure" goto :configure_only
if /i "%~1"=="debug"     goto :debug
if /i "%~1"=="release"   goto :release
if not "%~1"==""         goto :invalid_action

call :configure      || exit /b 1
call :build Debug    || exit /b 1
call :build Release  || exit /b 1
exit /b 0

:configure_only
call :configure
exit /b %errorlevel%

:debug
call :configure || exit /b 1
call :build Debug
exit /b %errorlevel%

:release
call :configure || exit /b 1
call :build Release
exit /b %errorlevel%

:configure
REM --- locate VS2026 (18.x), fall back to the default install path ---
REM vswhere path contains "(x86)", so it must not be used inside an if(...) block.
if not exist "!VSWHERE!" goto :vswhere_done
REM #region das
if defined CESIUM_VS2026_PIN_MSVC goto :find_vs2026
REM #endregion
for /f "usebackq tokens=*" %%i in (`""!VSWHERE!" -products * -latest -property installationPath"`) do set "VS_ROOT=%%i"
REM #region das
goto :vswhere_done
:find_vs2026
set "VS2026_VERSION_RANGE=[18.0,19.0)"
for /f "usebackq tokens=*" %%i in (`""!VSWHERE!" -products * -prerelease -version "!VS2026_VERSION_RANGE!" -latest -property installationPath"`) do set "VS_ROOT=%%i"
REM #endregion
:vswhere_done
REM v180 only exists in VS2026; anything else (e.g. only VS2022 found) falls back.
if defined VS_ROOT if exist "!VS_ROOT!\MSBuild\Microsoft\VC\v180" goto :vs_root_ok
set "VS_ROOT=S:\Soft\VS2026"
:vs_root_ok

REM #region das
if exist "!VS_ROOT!\VC\Tools\MSVC\!MSVC_TOOLSET_VERSION!" goto :toolset_ok
echo [error] MSVC toolset directory !MSVC_TOOLSET_VERSION! not found. Install "MSVC v143 - VS 2022 C++ x64/x86 build tools (v14.34)".
REM #endregion
exit /b 1
:toolset_ok
if exist "!VS_ROOT!\MSBuild\Microsoft\VC\v170\Platforms\x64\PlatformToolsets\v143" goto :platform_ok
echo [error] v143 platform toolset missing in "!VS_ROOT!".
exit /b 1
:platform_ok
REM #region das
if defined CESIUM_VS2026_PIN_MSVC (
    call :pin_msvc || exit /b 1
)
REM #endregion

REM --- validate the Unreal root (local builds must point at ...\Engine\Windows) ---
if exist "!UE_ROOT!\Engine\Build\Build.version" goto :ue_ok
echo [error] invalid UNREAL_ENGINE_ROOT: "!UE_ROOT!"
exit /b 1
:ue_ok
if exist "!UE_ROOT!\Engine\Source\ThirdParty\OpenSSL" goto :openssl_ok
echo [error] Unreal OpenSSL not found: "!UE_ROOT!\Engine\Source\ThirdParty\OpenSSL"
exit /b 1
:openssl_ok

REM #region das
where cmake >nul 2>&1
if errorlevel 1 if exist "%ProgramFiles%\CMake\bin\cmake.exe" set "PATH=%ProgramFiles%\CMake\bin;!PATH!"
where cmake >nul 2>&1
if errorlevel 1 if exist "!VS_ROOT!\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" set "PATH=!VS_ROOT!\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;!PATH!"
REM #endregion
where cmake >nul 2>&1
if errorlevel 1 (
    echo [error] CMake was not found in PATH.
    exit /b 1
)

REM --- drop a cache produced by another generator (build-vs2026 used to be Ninja) ---
if not exist "!BUILD_DIR!\CMakeCache.txt" goto :cache_ok
findstr /c:"CMAKE_GENERATOR:INTERNAL=!GENERATOR!" "!BUILD_DIR!\CMakeCache.txt" >nul
if errorlevel 1 (
    echo [info] generator changed, removing "!BUILD_DIR!"
    rmdir /s /q "!BUILD_DIR!"
)
:cache_ok

REM #region das
if not defined PKG_CONFIG (
    set "PKG_CONFIG=!BUILD_DIR!\host-tools\pkgconf\mingw64\bin\pkg-config.exe"
    if not exist "!PKG_CONFIG!" (
        cmake "-DPKG_CONFIG_ROOT=!BUILD_DIR!\host-tools\pkgconf" "-DEZVCPKG_BASEDIR=!EZVCPKG_BASEDIR!" -P "%~dp0prepare-pkg-config.cmake"
        if errorlevel 1 exit /b 1
    )
)
"!PKG_CONFIG!" --version >nul 2>&1
if errorlevel 1 (
    echo [error] pkg-config could not be executed: "!PKG_CONFIG!"
    exit /b 1
)
set "VCPKG_KEEP_ENV_VARS=!VCPKG_KEEP_ENV_VARS!;PKG_CONFIG"
REM #endregion

REM --- vcpkg overlays (openssl portfile / triplet) read the engine path from the environment ---
set "UNREAL_ENGINE_ROOT=!UE_ROOT!"
echo [info] Visual Studio: !VS_ROOT!
echo [info] Unreal Engine: !UE_ROOT!

REM #region das
if defined CESIUM_VS2026_PIN_MSVC (
    call :generate "-DCMAKE_GENERATOR_INSTANCE=!VS_ROOT!" "-DVCPKG_TRIPLET=x64-windows-unreal-v143"
    exit /b !errorlevel!
)
call :generate
exit /b %errorlevel%

:generate
cmake -S "%~dp0." -B "!BUILD_DIR!" -G "!GENERATOR!" -A x64 -T "!TOOLSET!" ^
    "-DUNREAL_ENGINE_ROOT=!UE_ROOT:\=/!" ^
    "-DEZVCPKG_BASEDIR=!EZVCPKG_BASEDIR!" ^
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ^
    "-DCMAKE_CXX_FLAGS=-MP -WX- /EHsc" %*
exit /b %errorlevel%

:pin_msvc
REM Set the MSBuild tool paths explicitly even when called from a developer prompt.
set "VCToolsVersion=!MSVC_TOOLSET_VERSION!"
set "VCToolsInstallDir=!VS_ROOT!\VC\Tools\MSVC\!VCToolsVersion!\"
set "VCTargetsPath="
set "VCPKG_VISUAL_STUDIO_PATH=!VS_ROOT!"
set "CESIUM_MSVC_BIN=!VCToolsInstallDir!bin\Hostx64\x64"
REM The installed folder is 14.34.31933, and the expected binaries report 14.34.31948.0.
powershell.exe -NoProfile -NonInteractive -Command ^
    "$ErrorActionPreference = 'Stop';" ^
    "foreach ($name in 'cl.exe', 'link.exe') {" ^
    "    $tool = Get-Item -LiteralPath (Join-Path $env:CESIUM_MSVC_BIN $name);" ^
    "    $version = $tool.VersionInfo.ProductVersion;" ^
    "    if ($version -ne '14.34.31948.0') {" ^
    "        [Console]::Error.WriteLine(('[error] {0}: expected 14.34.31948.0, found {1}' -f $tool.FullName, $version));" ^
    "        exit 1" ^
    "    }" ^
    "}"
if errorlevel 1 exit /b 1
set "VS_CMAKE_BIN=!VS_ROOT!\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
if exist "!VS_CMAKE_BIN!\cmake.exe" set "PATH=!VS_CMAKE_BIN!;!PATH!"
echo [info] MSVC v143: 14.34.31948
exit /b 0
REM #endregion

:build
cmake --build "!BUILD_DIR!" --config %~1 --target install -- /m /v:m
exit /b %errorlevel%

:clean
if exist "!BUILD_DIR!" rmdir /s /q "!BUILD_DIR!"
exit /b 0

:invalid_action
echo Unknown action: %~1

:help
REM #region das
echo Usage: !SCRIPT_NAME! [configure^|debug^|release^|clean^|help]
REM #endregion
echo Without an action, configures and installs both Debug and Release.
echo Env overrides: UE_ROOT, EZVCPKG_BASEDIR
exit /b 0

@echo off
REM Build the Windows SDK with the MSVC v143 binaries at version 14.34.31948.
REM #region das
setlocal
set "CESIUM_VS2026_PIN_MSVC=1"
call "%~dp0build-vs2026.bat" %*
exit /b %errorlevel%
REM #endregion

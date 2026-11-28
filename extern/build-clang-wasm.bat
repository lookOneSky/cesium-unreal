@echo off
REM #region das
setlocal
python -u "%~dp0build-clang-wasm.py" %*
exit /b %ERRORLEVEL%
REM #endregion

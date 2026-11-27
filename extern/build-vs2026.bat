@echo off
python "%~dp0build-vs2026.py" %*
exit /b %errorlevel%

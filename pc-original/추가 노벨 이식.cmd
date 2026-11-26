@echo off
setlocal
set "runner=python.exe"
if exist "%~dp0python\python.exe" set "runner=%~dp0python\python.exe"
"%runner%" -E -s -B -X utf8 "%~dp0novel_patch.py" %*
set "result=%errorlevel%"
if "%~1"=="" if not "%result%"=="0" pause
exit /b %result%

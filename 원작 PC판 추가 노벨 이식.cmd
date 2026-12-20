@echo off
setlocal
set "patch=%~dp0pc-original"
if not exist "%patch%\novel_patch.py" set "patch=%~dp0..\pc-original"
if not exist "%patch%\python\python.exe" (
    echo Extract the complete EverMaiden PC port kit before opening this tool.
    pause
    exit /b 1
)
"%patch%\python\python.exe" -E -s -B -X utf8 "%patch%\novel_patch.py" %*
set "result=%errorlevel%"
rem A failure always waits, with a dropped file too, so its message stays readable.
if not "%result%"=="0" pause
exit /b %result%

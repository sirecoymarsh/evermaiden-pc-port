@echo off
setlocal
set "kit=%~dp0"
if exist "%~dp0port-kit\make_pc_port.py" set "kit=%~dp0port-kit\"
if exist "%kit%..\python\python.exe" (
    set "EVERMAIDEN_PYTHON=%kit%..\python\python.exe"
    set "EVERMAIDEN_TOOLCHAIN=%kit%..\toolchain\bin"
    set "EVERMAIDEN_DEPS=%kit%..\deps"
    set "EVERMAIDEN_HACTOOL=%kit%..\hactool\hactool.exe"
)
rem The blocks below only choose the Python. cmd reads a parenthesized block whole, arguments and all, so a dropped
rem path with a closing parenthesis and no space broke it: the arguments are passed on the one line after them.
set "PY="
set "PYV="
if defined EVERMAIDEN_PYTHON (
    set "PY=%EVERMAIDEN_PYTHON%"
) else if defined VIRTUAL_ENV (
    set "PY=%VIRTUAL_ENV%\Scripts\python.exe"
) else if exist "%kit%..\.venv\Scripts\python.exe" (
    set "PY=%kit%..\.venv\Scripts\python.exe"
) else (
    where py.exe >nul 2>nul
    if errorlevel 1 (
        set "PY=python.exe"
    ) else (
        set "PY=py.exe"
        set "PYV=-3.11"
    )
)
"%PY%" %PYV% -E -s -B -X utf8 "%kit%make_pc_port.py" %*
set "result=%errorlevel%"
rem Opened by itself it always waits; with a dropped file it waits when that failed, so the message stays readable.
if "%~1"=="" pause
if not "%~1"=="" if not "%result%"=="0" pause
exit /b %result%

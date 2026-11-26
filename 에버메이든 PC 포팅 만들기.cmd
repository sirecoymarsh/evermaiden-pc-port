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
if defined EVERMAIDEN_PYTHON (
    "%EVERMAIDEN_PYTHON%" -E -s -B -X utf8 "%kit%make_pc_port.py" %*
) else if defined VIRTUAL_ENV (
    "%VIRTUAL_ENV%\Scripts\python.exe" -E -s -B -X utf8 "%kit%make_pc_port.py" %*
) else if exist "%kit%..\.venv\Scripts\python.exe" (
    "%kit%..\.venv\Scripts\python.exe" -E -s -B -X utf8 "%kit%make_pc_port.py" %*
) else (
    where py.exe >nul 2>nul
    if errorlevel 1 (
        python.exe -E -s -B -X utf8 "%kit%make_pc_port.py" %*
    ) else (
        py.exe -3.11 -E -s -B -X utf8 "%kit%make_pc_port.py" %*
    )
)
set "result=%errorlevel%"
if "%~1"=="" pause
exit /b %result%

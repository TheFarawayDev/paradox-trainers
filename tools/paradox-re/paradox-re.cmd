@echo off
rem Paradox RE command line shim: paradox-re <command> [options]   (see CONTRACTS.md / --help)
setlocal
set "PYTHONPATH=%~dp0.;%PYTHONPATH%"
python -P -m paradox_re %*
exit /b %errorlevel%

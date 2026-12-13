@echo off
rem Paradox RE setup: checks Python, installs the Python packages, builds the native accelerator
rem when the Visual Studio C++ build tools are installed, then runs 'paradox-re doctor'.
rem Usage: setup.cmd      (from any directory; safe to run again)
setlocal
set "HERE=%~dp0"
echo Paradox RE setup
echo.

echo [1/4] Python 3.12 or newer
where python >nul 2>nul
if errorlevel 1 goto no_python
python -c "import sys; sys.exit(0 if sys.version_info >= (3, 12) else 1)" >nul 2>nul
if errorlevel 1 goto old_python
for /f "delims=" %%v in ('python -c "import sys; print(sys.version.split()[0], sys.executable)"') do echo       found Python %%v
echo.

echo [2/4] Python packages (requirements.txt: capstone, pefile)
python -m pip install --disable-pip-version-check -q -r "%HERE%requirements.txt"
if errorlevel 1 goto pip_failed
echo       installed
echo.

echo [3/4] Native accelerator (optional, makes scans 10 to 50 times faster)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vs
set "VSPATH="
for /f "usebackq delims=" %%p in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%p"
if not defined VSPATH goto no_vs
if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" goto no_vs
echo       using %VSPATH%
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
call "%HERE%native\build.bat"
if errorlevel 1 goto build_failed
goto doctor

:no_vs
echo       Visual Studio C++ build tools not found, skipped. Paradox RE works without the
echo       accelerator, only slower. To build it, install the Visual Studio 2022 Build Tools with
echo       "Desktop development with C++" and run setup.cmd again.
goto doctor

:build_failed
echo       The native build failed (see above). Paradox RE works without it, only slower.

:doctor
echo.
echo [4/4] Check: paradox-re doctor
call "%HERE%paradox-re.cmd" doctor
if errorlevel 1 goto doctor_failed
echo.
echo Setup finished. Next steps:
echo   paradox-re.cmd profiles                                   list the game profiles
echo   paradox-re.cmd find --profile ^<game^>                      guided: from a number to a signature
echo   paradox-re.cmd profiles new ^<game^> --process ^<Game.exe^>   add a new game
exit /b 0

:no_python
echo error: python was not found on PATH. Install Python 3.12 or newer from python.org (tick
echo        "Add python.exe to PATH") and run setup.cmd again.
exit /b 1

:old_python
for /f "delims=" %%v in ('python -c "import sys; print(sys.version.split()[0])"') do echo error: Python %%v is too old; Paradox RE needs 3.12 or newer.
exit /b 1

:pip_failed
echo error: pip could not install the packages (see above). Check the network connection, or run
echo        the console as administrator if Python is installed for all users.
exit /b 1

:doctor_failed
echo error: 'paradox-re doctor' failed (see above).
exit /b 1

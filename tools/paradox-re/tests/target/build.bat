@echo off
rem Builds the Paradox RE test target with MSVC x64:
rem   target.exe     variant 1 (the "current game build")
rem   target_v2.exe  variant 2 (same program after a simulated game update: struct layouts and code
rem                  placement changed) for signature re-finding tests
rem Usage: tests\target\build.bat      (from any directory)
rem
rem Intermediate files go to a private directory under .work so concurrent builds do not collide.
rem An existing exe is deleted; if it is still running (cannot be deleted) it is renamed out of the
rem way instead (Windows allows renaming a running image) and deleted on a later build.
setlocal
set "HERE=%~dp0"
set "OBJ=%HERE%..\..\.work\target\build-%RANDOM%%RANDOM%"
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

rem (no parenthesised blocks around %VCVARS%: its "(x86)" would end the block early)
where cl >nul 2>nul
if not errorlevel 1 goto have_cl
if not exist "%VCVARS%" goto no_msvc
call "%VCVARS%" >nul 2>nul
where cl >nul 2>nul
if errorlevel 1 goto no_msvc
:have_cl
mkdir "%OBJ%\v1"
mkdir "%OBJ%\v2"
del /q "%HERE%*.old-*" >nul 2>nul

set "CLFLAGS=/nologo /O2 /W4 /WX /EHsc /MT /std:c++17 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS"
set "LINKFLAGS=/link /NOLOGO /INCREMENTAL:NO /DYNAMICBASE /HIGHENTROPYVA"

cl %CLFLAGS% /DTARGET_VARIANT=1 /Fo"%OBJ%\v1\\" /Fe"%OBJ%\target.exe" "%HERE%target.cpp" %LINKFLAGS%
if errorlevel 1 goto failed
cl %CLFLAGS% /DTARGET_VARIANT=2 /Fo"%OBJ%\v2\\" /Fe"%OBJ%\target_v2.exe" "%HERE%target.cpp" %LINKFLAGS%
if errorlevel 1 goto failed

call :install target.exe || goto failed
call :install target_v2.exe || goto failed
rmdir /s /q "%OBJ%"
echo built %HERE%target.exe and %HERE%target_v2.exe
exit /b 0

:install
if exist "%HERE%%1" del /q "%HERE%%1" >nul 2>nul
if exist "%HERE%%1" ren "%HERE%%1" "%1.old-%RANDOM%%RANDOM%"
move /y "%OBJ%\%1" "%HERE%%1" >nul
exit /b %errorlevel%

:no_msvc
echo error: MSVC not found: "%VCVARS%"
exit /b 1

:failed
rmdir /s /q "%OBJ%" 2>nul
echo error: target build failed
exit /b 1

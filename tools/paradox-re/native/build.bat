@echo off
rem Builds native\pre_native.dll (the Paradox RE accelerator) with MSVC x64.
rem Usage: native\build.bat [out.dll]   (from any directory)
rem   out.dll  optional output path (default native\pre_native.dll). Feature agents build private
rem            copies this way and point PARADOX_RE_NATIVE_DLL at them (see CONTRACTS.md).
rem
rem Intermediate files go to a private directory under .work\native so concurrent builds do not
rem collide; the finished DLL is moved into place at the end. paradox_re/native.py loads a shadow
rem copy of the DLL, so a rebuild never fails because a running Python process holds the file.
setlocal
set "HERE=%~dp0"
set "OBJ=%HERE%..\.work\native\build-%RANDOM%%RANDOM%"
set "OUT=%~f1"
if "%OUT%"=="" set "OUT=%HERE%pre_native.dll"
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

rem (no parenthesised blocks around %VCVARS%: its "(x86)" would end the block early)
where cl >nul 2>nul
if not errorlevel 1 goto have_cl
if not exist "%VCVARS%" goto no_msvc
call "%VCVARS%" >nul 2>nul
where cl >nul 2>nul
if errorlevel 1 goto no_msvc
:have_cl
mkdir "%OBJ%"
if not "%~1"=="" if not exist "%~dp1" mkdir "%~dp1"

cl /nologo /O2 /W4 /WX /LD /MT /GS- /DNDEBUG /D_CRT_SECURE_NO_WARNINGS ^
   /Fo"%OBJ%\\" /Fe"%OBJ%\pre_native.dll" ^
   "%HERE%pre_native.c" "%HERE%scan.c" "%HERE%pointers.c" ^
   /link /NOLOGO /INCREMENTAL:NO /IMPLIB:"%OBJ%\pre_native.lib" /PDB:"%OBJ%\pre_native.pdb"
if errorlevel 1 goto failed
move /y "%OBJ%\pre_native.dll" "%OUT%" >nul
if errorlevel 1 goto failed
rmdir /s /q "%OBJ%"
echo built %OUT%
exit /b 0

:no_msvc
echo error: MSVC not found: "%VCVARS%"
exit /b 1

:failed
rmdir /s /q "%OBJ%" 2>nul
echo error: native build failed
exit /b 1

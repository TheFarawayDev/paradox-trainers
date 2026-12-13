@echo off
rem Builds the offscreen UI harness. Usage: build.bat [output directory]   (default: %~dp0out)
rem All .obj files and harness.exe go to the output directory, so parallel builds into different
rem directories never clash. Compiles every src\ui\*.cpp unmodified (page_scanner.cpp is #included by
rem harness.cpp), the real core (log/config/sigs/memory/util), Dear ImGui + the DX11 backend, stubs.cpp
rem and the per-area stubs_<area>.cpp files.
setlocal EnableDelayedExpansion
set "HERE=%~dp0"
for %%I in ("%HERE%..\..") do set "ROOT=%%~fI"
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%HERE%out"
for %%I in ("%OUT%") do set "OUT=%%~fI"
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

if not defined VCToolsInstallDir (
    call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
    if errorlevel 1 (
        echo vcvars64.bat failed
        exit /b 1
    )
)

set "IMGUI=%ROOT%\third_party\imgui"
set "FLAGS=/nologo /std:c++20 /EHsc /W4 /O2 /MD /permissive- /utf-8 /MP /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DIMGUI_ENABLE_TEST_ENGINE"
set "INCS=/I"%ROOT%\src" /I"%IMGUI%" /I"%IMGUI%\backends" /I"%ROOT%\third_party\minhook\include""

rem The source list goes to a response file: with a deep checkout path the full command line would pass
rem cmd's 8191-character limit (the tail gets cut off silently).
set "RSP=%OUT%\sources.rsp"
> "%RSP%" echo "%HERE%harness.cpp"
>> "%RSP%" echo "%HERE%stubs.cpp"
rem Per-area fakes of edits.h (one file per feature package, so parallel work never clashes).
for %%S in (cheats country diplomacy units map tech) do >> "%RSP%" echo "%HERE%stubs_%%S.cpp"
for %%F in ("%ROOT%\src\ui\*.cpp") do (
    if /I not "%%~nxF"=="page_scanner.cpp" >> "%RSP%" echo "%%~fF"
)
for %%F in (log config sigs memory util) do >> "%RSP%" echo "%ROOT%\src\core\%%F.cpp"
>> "%RSP%" echo "%ROOT%\third_party\minhook\src\hde\hde64.c"
for %%F in (imgui imgui_draw imgui_tables imgui_widgets) do >> "%RSP%" echo "%IMGUI%\%%F.cpp"
>> "%RSP%" echo "%IMGUI%\backends\imgui_impl_dx11.cpp"

cl %FLAGS% %INCS% /Fo"%OUT%\obj\\" /Fe"%OUT%\harness.exe" @"%RSP%" /link /SUBSYSTEM:CONSOLE
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)
echo built "%OUT%\harness.exe"
exit /b 0

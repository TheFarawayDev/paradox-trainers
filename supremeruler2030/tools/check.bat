@echo off
rem Compile-check one or more source files without linking.  Usage: tools\check.bat src\core\log.cpp [more.cpp]
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
set ROOT=%~dp0..
if not exist "%ROOT%\build_check" mkdir "%ROOT%\build_check"
cl /nologo /c /std:c++20 /EHsc /W4 /permissive- /utf-8 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS ^
   /I"%ROOT%\src" /I"%ROOT%\third_party\imgui" /I"%ROOT%\third_party\imgui\backends" /I"%ROOT%\third_party\minhook\include" ^
   /Fo"%ROOT%\build_check\\" %*
exit /b %ERRORLEVEL%

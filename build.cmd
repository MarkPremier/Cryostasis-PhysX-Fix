@echo off
rem Builds PhysXLoader.dll (32-bit) from physxloader_proxy.c. Output goes next to this script.
setlocal
rem Avoid malformed quotes in the caller's PATH breaking vcvars32.
set "CALLER_PATH=%PATH%"
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
cd /d "%~dp0"
if /i "%~1"=="gpu-study" (
    cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /MT gpu_study.c /link kernel32.lib user32.lib || exit /b 1
    exit /b 0
)
if /i "%~1"=="benchmark" (
    cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /MT spark_bench.c /link kernel32.lib user32.lib || exit /b 1
    exit /b 0
)
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /LD /MT physxloader_proxy.c /link /DEF:physxloader_proxy.def /OUT:PhysXLoader.dll kernel32.lib user32.lib || exit /b 1
del /q physxloader_proxy.obj physxloader_proxy.exp physxloader_proxy.lib PhysXLoader.exp PhysXLoader.lib 2>nul
echo Built %~dp0PhysXLoader.dll
if /i not "%~1"=="test" if /i not "%~1"=="compile-tests" exit /b 0
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /MT tests.c /link kernel32.lib user32.lib || exit /b 1
if /i "%~1"=="compile-tests" exit /b 0
rem The PhysX runtime needs the caller's PATH (it includes PhysX\Common).
set "PATH=%CALLER_PATH%"
.\tests.exe --sparks || exit /b 1
.\tests.exe || exit /b 1

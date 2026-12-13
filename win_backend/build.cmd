@echo off
rem The GUI build calls this entry point inside its own setlocal.
if /i "%~1"=="--setup" goto setup
setlocal
cd /d "%~dp0" || exit /b 1
call :setup || exit /b 1
where.exe python.exe >nul 2>&1 || (
    echo Missing x64 Python 3.10 or newer on PATH. 1>&2
    exit /b 1
)
python.exe build.py
exit /b %errorlevel%

:setup
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" exit /b 0
if not defined VC_VARS64 if defined VCVARS set "VC_VARS64=%VCVARS%"
if defined VC_VARS64 goto initVS
if defined VSINSTALLDIR if exist "%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat" set "VC_VARS64=%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat"
if defined VC_VARS64 goto initVS
for %%i in (vcvars64.bat) do set "VC_VARS64=%%~$PATH:i"
if defined VC_VARS64 goto initVS
set "_vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%_vswhere%" goto missingVS
for /f "usebackq delims=" %%i in (`"%_vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VC_VARS64=%%i\VC\Auxiliary\Build\vcvars64.bat"

:initVS
if not exist "%VC_VARS64%" goto missingVS
call "%VC_VARS64%" || exit /b 1
exit /b 0

:missingVS
echo Install Visual Studio 2022 C++ x64 tools and Windows SDK. 1>&2
echo Use an x64 Native Tools prompt or set VC_VARS64 to vcvars64.bat. 1>&2
exit /b 1

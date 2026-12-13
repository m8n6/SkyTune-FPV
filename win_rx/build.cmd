@echo off
setlocal
cd /d "%~dp0.." || exit /b 1
call "%~dp0..\win_backend\build.cmd" --setup || exit /b 1
if defined LLVM_BIN set "PATH=%LLVM_BIN%;%PATH%"
if defined NINJA_BIN set "PATH=%NINJA_BIN%;%PATH%"
rem Try conventional LLVM and Visual Studio installations after PATH.
if defined VSINSTALLDIR set "PATH=%PATH%;%VSINSTALLDIR%\VC\Tools\Llvm\x64\bin;%VSINSTALLDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%VSINSTALLDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
set "PATH=%PATH%;%ProgramFiles%\LLVM\bin"
for %%i in (cmake.exe ninja.exe clang-cl.exe) do (
    where.exe %%i >nul 2>&1 || (
        echo Missing %%i. Install CMake 3.22+, Ninja and x64 LLVM with clang-cl on PATH. 1>&2
        echo You can also set LLVM_BIN and NINJA_BIN to their bin directories. 1>&2
        exit /b 1
    )
)
if not exist "kepyur\native\dsp\sources.cmake" (
    echo Missing kepyur. Run git submodule update --init --depth 1 in the repository root. 1>&2
    exit /b 1
)
for %%i in (birriasdr.dll libusb-1.0.dll) do if not exist "win_backend\dist\%%i" (
    echo Missing %%i. Build the offline backend first with win_backend\build.cmd. 1>&2
    exit /b 1
)
cmake -G Ninja -S win_rx -B build\win -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build\win --parallel 8 %*
exit /b %errorlevel%

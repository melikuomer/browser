@echo off
rem Native Windows build. scripts/build-windows.sh is the one build script (the source list
rem lives there), so this only finds Git for Windows' bash and runs it.
rem Needs: Git for Windows, zig and Python on PATH. Output: out\browser-<label>.exe
rem   build-windows.bat            out\browser-dev.exe
rem   build-windows.bat release    out\browser-<commit12>.exe (clean tree only)
setlocal
set "BASH=%ProgramFiles%\Git\bin\bash.exe"
rem Not plain "bash" from PATH: on many machines that is WSL's launcher, which would build
rem inside Linux with Linux's toolchain instead.
if not exist "%BASH%" (
    echo Git for Windows not found at "%BASH%". Install it from https://git-scm.com/download/win
    exit /b 1
)
"%BASH%" "%~dp0scripts/build-windows.sh" %*

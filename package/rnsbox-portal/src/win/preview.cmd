@echo off
rem RNSBox board simulator: every board's web pages in a browser, no flashing.
rem   preview.cmd            start; each board keeps its state from the last run
rem   preview.cmd --reset    start every board from its defaults
rem Close the console window (or press Ctrl+C) to stop it.
setlocal
cd /d "%~dp0"
set "SCRIPT=%~dp0build-win.sh"
set "SCRIPT=%SCRIPT:\=/%"
if not exist "build\rnsbox.exe" (
    echo Building rnsbox.exe with MSYS2 UCRT64 - a minute or two...
    if exist "C:\msys64\usr\bin\bash.exe" (
        "C:\msys64\usr\bin\bash.exe" -l "%SCRIPT%"
    ) else (
        echo MSYS2 is not installed in C:\msys64 - see README.md, "Build".
    )
)
if not exist "build\rnsbox.exe" (
    echo.
    echo rnsbox.exe is missing: build it first - see README.md, "Build".
    pause
    exit /b 1
)
build\rnsbox.exe --simulate %*
if errorlevel 1 pause

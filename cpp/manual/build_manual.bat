@echo off
rem Makes "KiwiFreeDV Manual.pdf" in the main folder from manual.html. Needs Microsoft Edge.
setlocal
cd /d "%~dp0"
set "EDGE=%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe"
set "OUT=%~dp0..\..\KiwiFreeDV Manual.pdf"
set "TMPPDF=%TEMP%\kiwifreedv_manual_%RANDOM%.pdf"
set "PROFILE=%TEMP%\kiwifreedv_edge_%RANDOM%"
start "" /wait "%EDGE%" --headless --disable-gpu --user-data-dir="%PROFILE%" --no-pdf-header-footer --generate-pdf-document-outline --print-to-pdf="%TMPPDF%" "%~dp0manual.html"
if not exist "%TMPPDF%" echo Edge did not make the PDF.& exit /b 1
move /y "%TMPPDF%" "%OUT%" >nul || exit /b 1
rd /s /q "%PROFILE%" 2>nul
echo Done: KiwiFreeDV Manual.pdf

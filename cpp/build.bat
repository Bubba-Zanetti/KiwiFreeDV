@echo off
rem Builds build\Release\KiwiFreeDV.exe. Needs CMake and Visual Studio 2022 (Build Tools is enough).
cd /d "%~dp0"
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 || exit /b 1
cmake --build build --config Release --parallel || exit /b 1
copy /y build\Release\KiwiFreeDV.exe ..\KiwiFreeDV.exe >nul || exit /b 1
echo.
echo Done. The app is KiwiFreeDV.exe in the main folder.

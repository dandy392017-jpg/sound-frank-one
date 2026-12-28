@echo off
rem Richiede: Visual Studio 2022 (carico "Sviluppo di applicazioni desktop con C++"), CMake e Git
cd /d "%~dp0"
cmake -S . -B build -A x64 || goto errore
cmake --build build --config Release --parallel || goto errore
echo.
echo Fatto! Il programma e' in build\SoundFrankOne_artefacts\Release\
explorer build\SoundFrankOne_artefacts\Release
pause
exit /b 0
:errore
echo.
echo Compilazione fallita: copia il messaggio di errore qui sopra.
pause
exit /b 1

@echo off
rem Builds the Russian mod from your own game files and puts it into the game folder's mods folder.
rem usage: make-russian.bat <game folder>      (the folder that holds lumen.exe, romfs\ and ooz\)
rem Needs romfs\romfs.bin and ooz\ooz.pyd (the setup fetches ooz when you agree to it).
setlocal
set "GAME=%~1"
if "%GAME%"=="" (
    echo usage: make-russian.bat ^<game folder^>
    exit /b 2
)
set "HERE=%~dp0"
set "PY=%HERE%..\python\python.exe"
if not exist "%PY%" set "PY=python"
if not exist "%GAME%\romfs\romfs.bin" ( echo no romfs\romfs.bin in %GAME% & exit /b 1 )
if not exist "%GAME%\ooz\ooz.pyd" ( echo no ooz\ooz.pyd in %GAME%: run the setup and agree to fetch ooz & exit /b 1 )
set "TMPOUT=%GAME%\mods-ru-build"
if exist "%TMPOUT%" rmdir /s /q "%TMPOUT%"
"%PY%" "%HERE%ru_patch.py" --romfs "%GAME%\romfs\romfs.bin" --index "%GAME%\romfs\index.json" --ooz "%GAME%\ooz\ooz.pyd" --out "%TMPOUT%" %2 %3 %4 %5
if errorlevel 1 ( echo the Russian mod was not built & exit /b 1 )
if not exist "%GAME%\mods" mkdir "%GAME%\mods"
if exist "%GAME%\mods\ru-trpfd" rmdir /s /q "%GAME%\mods\ru-trpfd"
if exist "%GAME%\mods\RU-Z-A" rmdir /s /q "%GAME%\mods\RU-Z-A"
move "%TMPOUT%\ru-trpfd" "%GAME%\mods\ru-trpfd" >nul
move "%TMPOUT%\RU-Z-A" "%GAME%\mods\RU-Z-A" >nul
rmdir /s /q "%TMPOUT%"
echo.
echo Done. Set the game language to Russian in the launcher (or lang = ru in lumen.ini) and start the game.
echo If you also use other mods, keep ru-trpfd first in mods_order: ru-trpfd^|RU-Z-A

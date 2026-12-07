@echo off
setlocal
if not exist "%ProgramFiles(x86)%\WinFsp\bin\winfsp-x64.dll" if not exist "%ProgramFiles%\WinFsp\bin\winfsp-x64.dll" (
    echo Install WinFsp first, then run this installer again.
    pause
    exit /b 1
)
set "dest=%LOCALAPPDATA%\Trypillia"
if not exist "%dest%" mkdir "%dest%" || exit /b 1
copy /y "%~dp0trypillia-drive.exe" "%dest%\trypillia-drive.exe" >nul || exit /b 1
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v TrypilliaDrive /t REG_SZ /d "\"%dest%\trypillia-drive.exe\"" /f >nul || exit /b 1
start "" "%dest%\trypillia-drive.exe"

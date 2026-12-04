@echo off
REM Install Boom808 Slots.bat — installs "Boom808 Slots v1.vst3" into the system VST3 folder.
REM Run from the unzipped boom808-slots-v1.zip folder. Requests admin if needed.

set "DEST=C:\Program Files\Common Files\VST3"
set "SRC=%~dp0Boom808 Slots v1.vst3"

REM --- Ask for admin if we do not have it ---
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo Requesting admin rights...
    powershell -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

if not exist "%SRC%" (
    echo ERROR: "Boom808 Slots v1.vst3" was not found next to this file.
    echo Unzip boom808-slots-v1.zip first, then run this file from that folder.
    pause
    exit /b 1
)

REM --- Warn if Studio One is running (it may hold the old file) ---
tasklist /FI "IMAGENAME eq Studio One.exe" 2>nul | find /I "Studio One.exe" >nul
if %errorlevel% equ 0 (
    echo WARNING: Studio One is running.
    echo Close Studio One before you install, or the old Boom808 file
    echo may stay locked and the install will fail.
    echo.
    pause
)

REM --- Remove any old Boom808 version ---
for /d %%D in ("%DEST%\Boom808 Slots v*.vst3") do (
    echo Removing old %%~nxD ...
    rmdir /s /q "%%D"
)

REM --- Copy the new version ---
echo Installing "Boom808 Slots v1.vst3" to %DEST% ...
xcopy /E /I /Y "%SRC%" "%DEST%\Boom808 Slots v1.vst3" >nul
if %errorlevel% neq 0 (
    echo ERROR: copy failed. Studio One may still hold the old file.
    echo Close Studio One and run this file again.
    pause
    exit /b 1
)

echo.
echo Done. Open Studio One and rescan plugins.
pause

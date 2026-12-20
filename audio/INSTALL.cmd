@echo off
setlocal EnableExtensions
cd /d "%~dp0" || exit /b 1
set "log=%~dp0Audio-install.txt"
set "p=%ProgramFiles%\TriForge-J813-Audio-A3"
set "key=HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters"
echo A3 %date% %time% >>"%log%"
call :install >>"%log%" 2>&1
set "rc=%errorlevel%"
type "%log%"
if "%rc%"=="2" echo Restart Windows and run INSTALL.cmd again to finish A3.
if "%rc%"=="1" echo Setup incomplete. Read Audio-install.txt.
if "%rc%"=="0" echo Restart Windows and run REPAIR34.cmd before playback.
pause
exit /b %rc%
:install
fltmc >nul 2>&1 || exit /b 1
if not exist "tuning\manifest.json" (echo Missing locally provisioned J813 tuning. & exit /b 1)
if not exist "tuning\AID42\" (echo Missing J813 AID42. & exit /b 1)
check.exe preflight || exit /b 1
reg add "%key%" /v SpeakerAudible /t REG_DWORD /d 0 /f || exit /b 1
reg add "%key%" /v SpeakerguardRequired /t REG_DWORD /d 1 /f || exit /b 1
verify.exe bound && goto setup
echo Installing A3 kernel driver
pnputil /add-driver driver\AppleAopAudio.inf /install
set "pnprc=%errorlevel%"
echo PnP result %pnprc%
if "%pnprc%"=="3010" exit /b 2
verify.exe bound || exit /b 1
exit /b 2
:setup
check.exe || exit /b 1
if not exist "%p%" mkdir "%p%"
if not exist "%p%" exit /b 1
for %%F in (speakerguardd.exe sgv2_apo.dll verify.exe) do (
 fc /b "%%F" "%p%\%%F" >nul 2>&1 || copy /y "%%F" "%p%\%%F" || exit /b 1
)
xcopy "tuning" "%p%\tuning" /E /I /Y || exit /b 1
cd /d "%p%" || exit /b 1
echo Register speaker effect and verify COM
".\speakerguardd.exe" register-apo --dll "%p%\sgv2_apo.dll" || exit /b 1
".\verify.exe" || exit /b 1

echo Validate board calibration
".\speakerguardd.exe" provision --tuning "%p%\tuning" --voicing-pre || exit /b 1

:start
echo Start protected audio
".\verify.exe" service || exit /b 1
".\speakerguardd.exe" status --json || exit /b 1
echo Protected service installed. Restart and run REPAIR34.cmd for endpoint verification.
exit /b 0

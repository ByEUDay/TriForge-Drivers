@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "log=%~dp0Audio-repair34.txt"
echo A3.4 %date% %time% >"%log%"
echo Before repair >>"%log%"
call :snapshot >>"%log%" 2>&1
call :fix >>"%log%" 2>&1
set "rc=%errorlevel%"
cd /d "%~dp0"
echo After repair rc=%rc% >>"%log%"
call :snapshot >>"%log%" 2>&1
type "%log%"
if "%rc%"=="0" echo Effect verified. Restart Windows and run PLAY34.cmd during playback.
if not "%rc%"=="0" echo Repair incomplete. Keep Audio-repair34.txt.
pause
exit /b %rc%
:fix
fltmc >nul 2>&1 || exit /b 1
if not exist "tuning\AID42\" exit /b 1
if not exist "tuning\manifest.json" exit /b 1
".\endpoint.exe"
".\verify.exe" bound || (echo Run INSTALL.cmd to restore A3 first. & exit /b 1)
".\check.exe" || exit /b 1
set "p=%ProgramFiles%\TriForge-J813-Audio-A3"
for %%f in (speakerguardd.exe sgv2_apo.dll verify.exe) do (
 fc /b "%%f" "%p%\%%f" >nul || exit /b 1
)
fc /b "tuning\manifest.json" "%p%\tuning\manifest.json" >nul || exit /b 1
copy /y "bind32.exe" "%p%\bind32.exe" || exit /b 1
fc /b "bind32.exe" "%p%\bind32.exe" >nul || exit /b 1
pushd "%p%" || exit /b 1
echo Restore speaker interface registration. Direct endpoint access may be denied until bind32.
".\speakerguardd.exe" register-apo --dll "%p%\sgv2_apo.dll" || exit /b 1
if not exist "%ProgramData%\AuroraSilicon\speakerguardd\params.bin" (
 ".\speakerguardd.exe" provision --tuning "%p%\tuning" --voicing-pre || exit /b 1
)
echo Restore automatic protection service
".\verify.exe" service || exit /b 1
rem Restart only after unexpected process failure. Leave reported protection faults stopped.
sc failure AuroraSpeakerGuard reset= 86400 actions= restart/10000/restart/30000/""/0
sc qfailure AuroraSpeakerGuard
sc qc AuroraSpeakerGuard || exit /b 1
".\speakerguardd.exe" status --json || exit /b 1
".\verify.exe" || exit /b 1
echo Bind active endpoint
".\bind32.exe"
set "bindrc=%errorlevel%"
popd
".\endpoint.exe" || exit /b 1
if not "%bindrc%"=="0" exit /b 1
set "key=HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters"
reg add "%key%" /v SpeakerguardRequired /t REG_DWORD /d 1 /f || exit /b 1
reg add "%key%" /v SpeakerAudible /t REG_DWORD /d 1 /f || exit /b 1
".\persist33.exe" || (
 reg add "%key%" /v SpeakerAudible /t REG_DWORD /d 0 /f
 exit /b 1
)
exit /b 0

:snapshot
echo %date% %time%
sc query AppleSmc
sc query AppleAopAudio
sc query AuroraSpeakerGuard
sc query AudioEndpointBuilder
sc query Audiosrv
reg query HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters /v SpeakerAudible
".\endpoint.exe"
".\check.exe"
tasklist /m sgv2_apo.dll
wevtutil qe System /q:"*[System[Provider[@Name='Service Control Manager'] and (EventID=7031 or EventID=7023 or EventID=7000 or EventID=7001 or EventID=7034)]]" /rd:true /c:40 /f:text | findstr /i "AuroraSpeakerGuard SpeakerGuard AppleAopAudio AppleSmc"
pushd "%ProgramFiles%\TriForge-J813-Audio-A3" || exit /b 1
".\speakerguardd.exe" status --json
popd
exit /b 0

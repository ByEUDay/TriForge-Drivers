@echo off
setlocal
cd /d "%~dp0"
call :report >Audio-check.txt 2>&1
type Audio-check.txt
pause
exit /b
:report
check.exe
verify.exe bound
sc query AuroraSpeakerGuard
reg query HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters /v SpeakerAudible
pnputil /enum-devices /connected /class AudioEndpoint
cd /d "%ProgramFiles%\TriForge-J813-Audio-A3" || exit /b 1
".\verify.exe"
for /l %%i in (1,1,3) do (
 ".\speakerguardd.exe" status --json
 timeout /t 1 /nobreak >nul
)

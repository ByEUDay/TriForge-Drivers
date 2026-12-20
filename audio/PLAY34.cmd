@echo off
setlocal
cd /d "%~dp0" || exit /b 1
call :probe >Audio-play34.txt 2>&1
type Audio-play34.txt
pause
exit /b
:probe
echo A3.4 %date% %time%
sc query AppleSmc
sc query Audiosrv
".\endpoint.exe"
tasklist /m sgv2_apo.dll
wevtutil qe Microsoft-Windows-CodeIntegrity/Operational /q:"*[System[(EventID=3033 or EventID=3077)]]" /rd:true /c:30 /f:text | findstr /i "sgv2_apo.dll"
check.exe
verify.exe bound
sc query AuroraSpeakerGuard
reg query HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters /v SpeakerAudible
pnputil /enum-devices /connected /class AudioEndpoint
cd /d "%ProgramFiles%\TriForge-J813-Audio-A3" || exit /b 1
".\verify.exe"
for /l %%i in (1,1,6) do (
 ".\speakerguardd.exe" status --json
 timeout /t 1 /nobreak >nul
)

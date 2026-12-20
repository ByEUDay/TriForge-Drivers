@echo off
reg add HKLM\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters /v SpeakerAudible /t REG_DWORD /d 0 /f
sc stop AuroraSpeakerGuard
pause

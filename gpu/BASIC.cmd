@echo off
setlocal EnableExtensions DisableDelayedExpansion
if /i not "%SystemDrive%"=="X:" goto fail
set "vol="
for %%D in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist "%%D:\Program Files\TriForge-J813-Boot\parked884" if exist "%%D:\Windows\System32\Config\SYSTEM" (
 if defined vol goto fail
 set "vol=%%D:"
)
if not defined vol goto fail
reg load HKLM\J813Offline889 "%vol%\Windows\System32\Config\SYSTEM" || goto fail
"%~dp0basic.exe"
set "rc=%errorlevel%"
reg unload HKLM\J813Offline889 || goto fail
if not "%rc%"=="0" goto fail
echo GPU startup flags cleared. Restart Windows for basic display.
exit /b 0
:fail
echo Recovery not confirmed. Requires ARM64 WinRE and unlocked Windows drive.
exit /b 1

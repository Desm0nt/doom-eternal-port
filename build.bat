@echo off
rem DOOM Eternal Mobile (DM_GAME=eternal, org.doometernal.port): build, sign and optionally install the release APK (wraps tools\build_apk.ps1; see README.md "Building").
rem   build.bat [-Install <adb serial>] [-DriverApk <released DOOM-Eternal-Mobile apk>] [-Validation]
setlocal
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\build_apk.ps1" %*
exit /b %ERRORLEVEL%

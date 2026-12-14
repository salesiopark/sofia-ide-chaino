@echo off
cd /d "%~dp0"
if exist "%~dp0out\ide-chaino.exe" (
    start "" "%~dp0out\ide-chaino.exe"
    exit /b 0
)
node scripts\cargo-run.mjs run

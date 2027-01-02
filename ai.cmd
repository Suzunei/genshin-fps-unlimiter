@echo off
setlocal
call "%~dp0external.cmd" -Upscaler QuickSR -MotionBackend Hybrid %*
exit /b %errorlevel%

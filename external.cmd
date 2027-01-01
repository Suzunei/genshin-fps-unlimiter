@echo off
setlocal
call "%~dp0start.cmd" -Mode External %*
exit /b %errorlevel%

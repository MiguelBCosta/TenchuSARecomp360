@echo off
rem Abre o assistente de compilacao (precisa do Python 3 instalado).
cd /d "%~dp0"
python tools\build.py %*
if errorlevel 1 pause

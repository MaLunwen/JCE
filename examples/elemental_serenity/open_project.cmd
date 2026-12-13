@echo off
setlocal DisableDelayedExpansion
for %%P in (python.exe) do set "JCE_PYTHON=%%~$PATH:P"
if not defined JCE_PYTHON (
    echo Install Python 3 and add python.exe to PATH.
    pause
    exit /b 1
)
"%JCE_PYTHON%" -I "%~dp0..\open_project.py" elemental_serenity
if errorlevel 1 (
    pause
    exit /b 1
)

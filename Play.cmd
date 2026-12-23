@echo off
if not "%~1"=="" goto args
start "" "%~dp0python\pythonw.exe" -E -s "%~dp0engine\play.py"
exit /b
:args
"%~dp0python\python.exe" -E -s "%~dp0engine\play.py" %*

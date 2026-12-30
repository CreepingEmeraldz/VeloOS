@echo off
rem The watch in a window, with all its apps and games (tools/watch-sim.py). Double-click it.
setlocal
where py >nul 2>nul
if %errorlevel%==0 (py -3 "%~dp0watch-sim.py" %*) else (python "%~dp0watch-sim.py" %*)
if errorlevel 1 pause

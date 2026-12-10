@echo off
cd /d "%~dp0"
where py >nul 2>nul && (py -3 -m pip install --user --quiet pillow fonttools & py -3 server.py) || (python -m pip install --user --quiet pillow fonttools & python server.py)
pause

@echo off
rem Kiwi FreeDV Feeder - first run sets up a private Python environment, later runs just start the app.
cd /d "%~dp0"
if not exist .venv\Scripts\python.exe (
  echo Setting up Python environment, this takes a minute the first time...
  py -3 -m venv .venv || python -m venv .venv
  .venv\Scripts\python.exe -m pip install --upgrade pip
  .venv\Scripts\python.exe -m pip install -r requirements.txt
)
start "" .venv\Scripts\pythonw.exe kiwi_freedv.py

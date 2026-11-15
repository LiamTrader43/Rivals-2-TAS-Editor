@echo off
rem Runs the TAS controller with the Windows Python launcher, so an MSYS
rem python3 earlier on PATH isn't picked up by mistake.
py -3 "%~dp0tas.py" %*

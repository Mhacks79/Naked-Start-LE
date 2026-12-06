@echo off
rem Builds the offline bench. Needs two environment variables:
rem   SKSE_SDK   the root of the SKSE Legendary Edition SDK (the folder with common\ and skse\)
rem   VCVARS32   the path of vcvars32.bat from the Visual Studio x86 build tools
rem The SDK's common library must already be built (Release).
rem Optional arguments replace one source each (the script that proves each rule catches
rem something uses them): %1 Core.cpp, %2 Engine.cpp, %3 Verify.cpp
if "%SKSE_SDK%"=="" (echo set SKSE_SDK first & exit /b 1)
if "%VCVARS32%"=="" (echo set VCVARS32 first & exit /b 1)
call "%VCVARS32%" >nul 2>nul
cd /d "%~dp0"
if not exist build mkdir build
set SRCCORE=%~dp0..\Core.cpp
set SRCENG=%~dp0..\Engine.cpp
set SRCVER=%~dp0..\Verify.cpp
if not "%1"=="" set SRCCORE=%1
if not "%2"=="" set SRCENG=%2
if not "%3"=="" set SRCVER=%3
cl /EHsc /W3 /MT /O2 /nologo /I"%SKSE_SDK%" /I"%SKSE_SDK%\skse" /I. /I.. /FI common/IPrefix.h /D_CRT_SECURE_NO_WARNINGS /DRUNTIME /DRUNTIME_VERSION=0x09200000 /Fo"build\\" harness.cpp "%SRCCORE%" "%SRCENG%" "%SRCVER%" ..\Settings.cpp fakegame.cpp "%SKSE_SDK%\common\Builds\Release\common_vc9.lib" shell32.lib comdlg32.lib user32.lib psapi.lib /link /DYNAMICBASE:NO /BASE:0x30000000 /FIXED /out:build\harness.exe

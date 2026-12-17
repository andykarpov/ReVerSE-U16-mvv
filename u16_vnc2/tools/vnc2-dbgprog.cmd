@echo off
rem Flash a VNC2 through its one-wire debug pin (header X3.6 on ReVerSE-U16)
rem with FTDI's own VinPrg.exe, using any USB-UART adapter instead of the
rem VNC2 Debug Module. See ..\docs\dbg_wiring.png and README.md.
rem
rem   vnc2-dbgprog.cmd COM5 -a                              probe the chip
rem   vnc2-dbgprog.cmd COM5 -d "VNC2 Debug" firmware.rom    flash
rem
rem VinPrg.exe and VinDbg.dll come from the Vinculum II Toolchain; set
rem VNC2_TOOLS to their folder if it is not installed in the default place.
rem VNC2_DBG_LOG=file writes a hex log of all traffic.
setlocal EnableExtensions

if "%~1"=="" goto usage
set "VNC2_DBG_COM=%~1"
shift
rem the Debug Module never echoes; a diode-joined TX/RX always does
if not defined VNC2_DBG_ECHO set "VNC2_DBG_ECHO=strip"

set "SHIM=%~dp0ftd2xx-shim\prebuilt\ftd2xx.dll"
if not exist "%SHIM%" (
	echo ftd2xx shim not found: %SHIM%
	exit /b 1
)

if not defined VNC2_TOOLS (
	if exist "%ProgramFiles(x86)%\FTDI\Vinculum II Toolchain\Tools\bin\VinPrg.exe" (
		set "VNC2_TOOLS=%ProgramFiles(x86)%\FTDI\Vinculum II Toolchain\Tools\bin"
	) else if exist "%ProgramFiles%\FTDI\Vinculum II Toolchain\Tools\bin\VinPrg.exe" (
		set "VNC2_TOOLS=%ProgramFiles%\FTDI\Vinculum II Toolchain\Tools\bin"
	)
)
if not exist "%VNC2_TOOLS%\VinPrg.exe" (
	echo VinPrg.exe not found. Install the Vinculum II Toolchain or set VNC2_TOOLS
	echo to the folder with VinPrg.exe and VinDbg.dll.
	exit /b 1
)

rem a private copy, so the shim never replaces the real ftd2xx.dll for the
rem toolchain itself (the IDE and a real Debug Module keep working)
set "WORK=%TEMP%\vnc2dbg"
if not exist "%WORK%" mkdir "%WORK%"
copy /y "%VNC2_TOOLS%\VinPrg.exe" "%WORK%\" >nul || exit /b 1
copy /y "%VNC2_TOOLS%\VinDbg.dll" "%WORK%\" >nul || exit /b 1
copy /y "%SHIM%" "%WORK%\ftd2xx.dll" >nul || exit /b 1

set ARGS=
:collect
if "%~1"=="" goto run
set ARGS=%ARGS% "%~1"
shift
goto collect

:run
"%WORK%\VinPrg.exe" %ARGS%
exit /b %ERRORLEVEL%

:usage
echo usage: %~nx0 COMn [VinPrg options] [file.rom]
echo   %~nx0 COM5 -a
echo   %~nx0 COM5 -d "VNC2 Debug" firmware.rom
exit /b 1

@echo off
rem Builds FullOptimizer.exe with Visual Studio 2022 (MSVC)
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
  echo Visual Studio with C++ tools not found.
  exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "OUT=FullOptimizer.exe"
if not "%~1"=="" set "OUT=%~1"
if not exist build mkdir build

set RES=
if exist src\app.rc (
  rc /nologo /fo build\app.res src\app.rc || exit /b 1
  set RES=build\app.res
)

cl /nologo /std:c++17 /O2 /MT /EHsc /utf-8 /W3 /we4129 /DUNICODE /D_UNICODE /Fobuild\ /Fe:"%OUT%" src\*.cpp %RES% ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" ^
   d2d1.lib dwrite.lib dwmapi.lib dxgi.lib windowscodecs.lib powrprof.lib shell32.lib ole32.lib advapi32.lib user32.lib ws2_32.lib iphlpapi.lib comdlg32.lib tdh.lib
if errorlevel 1 exit /b 1
echo.
echo Build OK: %OUT%

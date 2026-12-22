@echo off
rem Builds build\x86\overlay.dll (to inject while developing) and the same DLL
rem as build\x86\dinput8.dll (for players), splitsecpclive-overlay.asi (for an
rem ASI loader), splitsecpclive-overlay-dev.asi (the development build for an
rem ASILoader install, taken over live by later dev injections),
rem eject.exe and inject_pid.exe. Needs Visual Studio
rem with the C++ tools; VSDEVCMD may point at its VsDevCmd.bat.
setlocal
if not defined VSDEVCMD (
  for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find Common7\Tools\VsDevCmd.bat`) do set "VSDEVCMD=%%i"
)
if not defined VSDEVCMD if exist "D:\VS2026\Common7\Tools\VsDevCmd.bat" set "VSDEVCMD=D:\VS2026\Common7\Tools\VsDevCmd.bat"
if not defined VSDEVCMD (
  echo Visual Studio with the C++ tools not found; set VSDEVCMD.
  exit /b 1
)
call "%VSDEVCMD%" -arch=x86 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
set HERE=%~dp0
set OUT=%HERE%build\x86
if not exist "%OUT%" mkdir "%OUT%"
rem Development build: injected overlay.dll, with live replacement support.
for %%f in (overlay paste bindhook mapfeed gamelog boot proxy threadhook) do cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS /DOVERLAY_DEV /c "%HERE%%%f.c" /Fo:"%OUT%\dev-%%f.obj" || exit /b 1
link /nologo /DLL "%OUT%\dev-overlay.obj" "%OUT%\dev-paste.obj" "%OUT%\dev-bindhook.obj" "%OUT%\dev-mapfeed.obj" "%OUT%\dev-gamelog.obj" "%OUT%\dev-boot.obj" "%OUT%\dev-proxy.obj" "%OUT%\dev-threadhook.obj" /OUT:"%OUT%\overlay.dll" /DEF:"%HERE%dinput8.def"
if errorlevel 1 exit /b 1
link /nologo /DLL "%OUT%\dev-overlay.obj" "%OUT%\dev-paste.obj" "%OUT%\dev-bindhook.obj" "%OUT%\dev-mapfeed.obj" "%OUT%\dev-gamelog.obj" "%OUT%\dev-boot.obj" "%OUT%\dev-proxy.obj" "%OUT%\dev-threadhook.obj" /OUT:"%OUT%\splitsecpclive-overlay-dev.asi" /NOIMPLIB /NOEXP
if errorlevel 1 exit /b 1
rem Release build: dinput8.dll, and the same objects without the DirectInput
rem exports for an ASI loader; neither needs runtime replacement.
for %%f in (overlay paste bindhook mapfeed gamelog boot proxy threadhook) do cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS /c "%HERE%%%f.c" /Fo:"%OUT%\rel-%%f.obj" || exit /b 1
link /nologo /DLL "%OUT%\rel-overlay.obj" "%OUT%\rel-paste.obj" "%OUT%\rel-bindhook.obj" "%OUT%\rel-mapfeed.obj" "%OUT%\rel-gamelog.obj" "%OUT%\rel-boot.obj" "%OUT%\rel-proxy.obj" "%OUT%\rel-threadhook.obj" /OUT:"%OUT%\dinput8.dll" /DEF:"%HERE%dinput8.def"
if errorlevel 1 exit /b 1
link /nologo /DLL "%OUT%\rel-overlay.obj" "%OUT%\rel-paste.obj" "%OUT%\rel-bindhook.obj" "%OUT%\rel-mapfeed.obj" "%OUT%\rel-gamelog.obj" "%OUT%\rel-boot.obj" "%OUT%\rel-proxy.obj" "%OUT%\rel-threadhook.obj" /OUT:"%OUT%\splitsecpclive-overlay.asi" /NOIMPLIB /NOEXP
if errorlevel 1 exit /b 1
rem Minimal ASI loader (proxy.c forwarding + asiloader.c loading *.asi on a
rem thread). For local development only: Ultimate ASI Loader's dinput8
rem crashes this SecuROM exe, a plain proxy of ours does not.
cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS /c "%HERE%asiloader.c" /Fo:"%OUT%\rel-asiloader.obj" || exit /b 1
link /nologo /DLL "%OUT%\rel-asiloader.obj" "%OUT%\rel-proxy.obj" /OUT:"%OUT%\asi-loader-dinput8.dll" /DEF:"%HERE%dinput8.def"
if errorlevel 1 exit /b 1
cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS "%HERE%eject.c" /Fo:"%OUT%\\" /Fe:"%OUT%\eject.exe"
if errorlevel 1 exit /b 1
cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS "%HERE%inject_pid.c" /Fo:"%OUT%\\" /Fe:"%OUT%\inject_pid.exe"
if errorlevel 1 exit /b 1
cl /nologo /O2 /W4 /MT /D_CRT_SECURE_NO_WARNINGS /LD "%HERE%drain.c" /Fo:"%OUT%\\" /Fe:"%OUT%\drain.dll" /link /NOIMPLIB
if errorlevel 1 exit /b 1
dir /b "%OUT%"

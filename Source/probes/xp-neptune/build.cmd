@echo off
setlocal
set "KIT=C:\WinDDK\7600.16385.1"
if not exist C:\xpnpt mkdir C:\xpnpt
copy /y "%~dp0xpnpt.*" C:\xpnpt\ >nul
copy /y "%~dp0xpnpt_ioctl.h" C:\xpnpt\ >nul
copy /y "%~dp0lab.c" C:\xpnpt\ >nul
copy /y "%~dp0xptri.c" C:\xpnpt\ >nul
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d C:\xpnpt
cl /nologo /c /W4 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpnpt.c
if errorlevel 1 exit /b 1
link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:DriverEntry@8 /nodefaultlib /machine:x86 /release /out:xpnpt.sys xpnpt.obj /libpath:"%KIT%\lib\wxp\i386" ntoskrnl.lib hal.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 lab.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" setupapi.lib newdev.lib advapi32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 xptri.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
echo XP Neptune driver, lab, and xptri built in C:\xpnpt

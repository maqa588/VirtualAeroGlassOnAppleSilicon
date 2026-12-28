@echo off
setlocal
set "VAG_OUTPUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d "%VAG_OUTPUT%"
if errorlevel 1 exit /b 1
cl /nologo /c /W4 /O1 /Zl /Gz /GS- /Oi /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0vagdisp.c" "%~dp0vagdd.c" "%~dp0vagnptring.c"
if errorlevel 1 exit /b 1
link /nologo /dll /entry:DrvEnableDriver@12 /subsystem:native,5.01 /osversion:5.01 /nodefaultlib /machine:x86 /release /export:DrvEnableDriver=_DrvEnableDriver@12 /out:vagdisp.dll vagdisp.obj vagdd.obj vagnptring.obj /libpath:"%KIT%\lib\wxp\i386" win32k.lib
exit /b %errorlevel%

@echo off
setlocal
set "KIT=C:\WinDDK\7600.16385.1"
if not exist C:\xpnpt mkdir C:\xpnpt
if not exist C:\xpnpt\triton9 mkdir C:\xpnpt\triton9
if not exist C:\xpnpt\triton9\compat mkdir C:\xpnpt\triton9\compat
copy /y "%~dp0xpnpt.*" C:\xpnpt\ >nul
if exist "%~dp0..\..\drivers\xp-vbe\vagvbe.c" copy /y "%~dp0..\..\drivers\xp-vbe\vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0..\..\drivers\xp-vbe\videoprt_min.h" copy /y "%~dp0..\..\drivers\xp-vbe\videoprt_min.h" C:\xpnpt\ >nul
if exist "%~dp0..\xp-vbe\vagvbe.c" copy /y "%~dp0..\xp-vbe\vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0..\xp-vbe\videoprt_min.h" copy /y "%~dp0..\xp-vbe\videoprt_min.h" C:\xpnpt\ >nul
if exist "%~dp0vagvbe.c" copy /y "%~dp0vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0videoprt_min.h" copy /y "%~dp0videoprt_min.h" C:\xpnpt\ >nul
copy /y "%~dp0xpnpt_ioctl.h" C:\xpnpt\ >nul
copy /y "%~dp0xpnpt_d3d11.*" C:\xpnpt\ >nul
copy /y "%~dp0xpd3d9.*" C:\xpnpt\ >nul
copy /y "%~dp0d3d9test.cpp" C:\xpnpt\ >nul
copy /y "%~dp0xpd3d8.*" C:\xpnpt\ >nul
copy /y "%~dp0d3d8test.cpp" C:\xpnpt\ >nul
copy /y "%~dp0d3d8_min.h" C:\xpnpt\ >nul
copy /y "%~dp0xpddraw.*" C:\xpnpt\ >nul
copy /y "%~dp0ddrawtest.cpp" C:\xpnpt\ >nul
copy /y "%~dp0ddraw7_min.h" C:\xpnpt\ >nul
copy /y "%~dp0xpopengl32.*" C:\xpnpt\ >nul
copy /y "%~dp0gltest.cpp" C:\xpnpt\ >nul
copy /y "%~dp0wglgears.cpp" C:\xpnpt\ >nul
copy /y "%~dp0lab.c" C:\xpnpt\ >nul
copy /y "%~dp0xptri.c" C:\xpnpt\ >nul
copy /y "%~dp0triton9\*.*" C:\xpnpt\triton9\ >nul
copy /y "%~dp0triton9\compat\*.*" C:\xpnpt\triton9\compat\ >nul
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d C:\xpnpt
cl /nologo /c /W4 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpnpt.c
if errorlevel 1 exit /b 1
link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:DriverEntry@8 /nodefaultlib /machine:x86 /release /out:xpnpt.sys xpnpt.obj /libpath:"%KIT%\lib\wxp\i386" ntoskrnl.lib hal.lib
if errorlevel 1 exit /b 1
if exist vagvbe.c (
    cl /nologo /c /W3 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 vagvbe.c
    if errorlevel 1 exit /b 1
    link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:DriverEntry@8 /nodefaultlib /machine:x86 /release /out:vagvbe.sys vagvbe.obj /libpath:"%KIT%\lib\wxp\i386" videoprt.lib
    if errorlevel 1 exit /b 1
)
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 lab.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" setupapi.lib newdev.lib advapi32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 xptri.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
set "TRINC=/I C:\xpnpt\triton9\compat /I C:\xpnpt\triton9 /I "%KIT%\inc\ddk" /I "%KIT%\inc\api" /I "%KIT%\inc\crt""
cl /nologo /c /TP /W2 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 %TRINC% triton9\tritonDxbc.c triton9\tritonDDI9_shader.c triton9\tritonDDI9_ff.c
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpnpt_d3d11.c
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 /I C:\xpnpt %TRINC% xpd3d9.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpd3d9.def /subsystem:windows,5.01 /machine:x86 /out:d3d9.dll xpd3d9.obj xpnpt_d3d11.obj tritonDxbc.obj tritonDDI9_shader.obj tritonDDI9_ff.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" d3d9test.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpd3d8.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpd3d8.def /subsystem:windows,5.01 /machine:x86 /out:d3d8.dll xpd3d8.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" d3d8test.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpddraw.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpddraw.def /subsystem:windows,5.01 /machine:x86 /out:ddraw.dll xpddraw.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" ddrawtest.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpopengl32.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpopengl32.def /subsystem:windows,5.01 /machine:x86 /out:opengl32.dll xpopengl32.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" gltest.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib opengl32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" wglgears.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib opengl32.lib
if errorlevel 1 exit /b 1
echo XP Neptune v0.8.0 (vagvbe.sys, xpnpt.sys, xptri.exe, d3d9.dll, d3d8.dll, ddraw.dll, opengl32.dll, wglgears.exe + test suites) built in C:\xpnpt

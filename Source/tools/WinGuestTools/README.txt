Virtual Aero Glass - Windows Guest Tools
==========================================

Windows XP SP3 x86 with a VirtIO GPU in Neptune mode:
Double-click Setup.exe and restart when installation finishes. This installs
the XPDM display miniport, Neptune transport, native DirectDraw/Direct3D 7/8/9
and the system OpenGL ICD (OpenGL 1.1-1.5 tested, not full conformance).
Normal applications use Windows' existing system DirectX and OpenGL DLLs.
For optional application-local compatibility testing only, copy the four DLLs
from %ProgramFiles%\Virtual Aero Glass\app-local beside the application's EXE.
Do not replace the Windows system DLLs. XP display-only Setup returns 3010
(reboot required); /quiet /norestart works for unattended installation.
XP installation log: %TEMP%\VAG-XP-Display.log.
With the XP full frontend present, SetupFull.exe installs the native display
package and updates the normal Guest Agent; Aero and TLS 1.2 are disabled on
XP. The XP display driver is version 0.6.0.1. DxDiag reports the configured
Neptune shared-memory aperture, not the physical VGA framebuffer size.
The XP display companion starts after sign-in and uses an independent COM3
link with the updated Virtual Aero Glass host to resize the guest desktop at
1x to the window. The normal COM2 guest agent remains available unchanged.

On Vista and later, Setup.exe delegates to the full Guest Tools installer:

Double-click Setup.exe to install or upgrade Virtual Aero Glass Guest Tools
(automatically detects 64-bit and 32-bit Windows Vista / 7 / 8 / 8.1 / 10 / 11):

1. Driver test certificate(s) (cert\WDKTestCert.cer or cert\root + cert\publisher)
2. Windows test-signing boot policy (bcdedit /set testsigning on)
3. WDDM Aero Glass / 3D display driver (viogpu3d.sys + neptune_umd.dll) with
   post-install PCI\VEN_1AF4&DEV_1050 binding verification
4. High-speed VirtIO-FS Shared Folders (viofs.sys + VirtioFsSvc + WinFsp Core
   on Windows 7 SP1 / 8 / 8.1 / 10 / 11, with automatic WebClient WebDAV
   fallback on Windows XP / Vista / Win7 RTM or before KB4474419)
5. Virtual Aero Glass Guest Agent (clipboard sync, drag-and-drop, DPI & clock
   sync, IP reporting, graceful shutdown & restart, offline update helper)
6. Modern HTTPS for Windows 7 / Vista (Schannel/WinHTTP TLS 1.2 + Root CAs)
7. Optional one-time Aero Glass performance assessment (winsat formal)

Unattended / command-line options:
  Setup.exe /quiet /norestart
  Setup.exe /quiet /norestart /notlsfix /nowinsat

Fallback batch scripts (command-line / troubleshooting):
  tools\InstallTools.bat [/quiet] [/norestart] [/notlsfix] [/nowinsat]
  tools\InstallTLSFix.bat [/quiet]

Installation logs:
  %ProgramData%\VirtualAeroGlass\install.log
  %SystemRoot%\inf\setupapi.dev.log (Windows SetupAPI driver installation log)

Third-Party Notices & Attributions
----------------------------------
WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos
  https://github.com/winfsp/winfsp
  Distributed as an unmodified official binary installer (redist\winfsp-*.msi)
  under the GNU General Public License v3 with the WinFsp FLOSS License
  Exception.

VirtIO-FS Guest Driver & Service (viofs.sys, virtiofs.exe)
  Derived from virtio-win/kvm-guest-drivers-windows (BSD-3-Clause).


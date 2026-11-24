@echo off
rem run-qemu.bat - boot CatOS with the AMD PCnet-PCI (Am79C970A) NIC.
rem The two network parameters are REQUIRED for CatOS networking:
rem   -netdev user,id=n0            (QEMU user-mode network stack)
rem   -device pcnet,netdev=n0       (AMD PCnet-PCI II / Am79C970A)
rem Other NIC types (e1000, rtl8139, virtio) are NOT supported by CatOS.

rem QEMU moved between machines/drives.  Pick whichever copy exists, and
rem fall back to PATH so the script still starts after an upgrade.
set QEMU=F:\Tools\qemu\qemu-system-i386.exe
if exist D:\Tools\qemu\qemu-system-i386.exe set QEMU=D:\Tools\qemu\qemu-system-i386.exe
if not exist "%QEMU%" set QEMU=qemu-system-i386.exe
set ISO=I:\Files\CatOS-grub\catos.iso
set DISK=I:\Files\CatOS-grub\disk.vhdx

"%QEMU%" ^
  -m 64 ^
  -no-reboot -no-shutdown ^
  -cdrom "%ISO%" ^
  -drive file=%DISK%,format=vhdx,if=ide ^
  -netdev user,id=n0,hostfwd=udp::9999-:9999 ^
  -device pcnet,netdev=n0 ^
  -boot order=d

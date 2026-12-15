$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/build.ps1"
$qemu = Get-Command qemu-system-i386 -ErrorAction SilentlyContinue
if ($qemu) { $qemuPath = $qemu.Source }
elseif (Test-Path 'C:\Program Files\qemu\qemu-system-i386.exe') { $qemuPath = 'C:\Program Files\qemu\qemu-system-i386.exe' }
else { throw 'Install QEMU and add qemu-system-i386 to PATH.' }
& $qemuPath -m 32M -no-reboot -no-shutdown -kernel "$PSScriptRoot/build/yiadom.elf"
if ($LASTEXITCODE -ne 0) { throw 'QEMU exited with an error.' }

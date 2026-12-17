$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/build.ps1"
$qemu = Get-Command qemu-system-i386 -ErrorAction SilentlyContinue
if ($qemu) { $qemuPath = $qemu.Source }
elseif (Test-Path 'C:\Program Files\qemu\qemu-system-i386.exe') { $qemuPath = 'C:\Program Files\qemu\qemu-system-i386.exe' }
else { throw 'Install QEMU and add qemu-system-i386 to PATH.' }

# Files are saved to this disk image. Delete it to start with a fresh disk.
$disk = Join-Path $PSScriptRoot 'yiadom-disk.img'
if (-not (Test-Path $disk)) {
    $file = [System.IO.File]::Create($disk)
    $file.SetLength(4MB)
    $file.Close()
    Write-Host 'Created a new 4 MiB disk image: yiadom-disk.img'
}

& $qemuPath -m 32M -no-reboot -no-shutdown -kernel "$PSScriptRoot/build/yiadom.elf" -drive "file=$disk,format=raw,index=0,media=disk"
if ($LASTEXITCODE -ne 0) { throw 'QEMU exited with an error.' }

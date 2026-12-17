# Builds Yiadom OS and boots it in QEMU: through GRUB from build/yiadom.iso,
# like a real PC, or with -Quick straight into the kernel (QEMU's -kernel),
# which is faster and doesn't need the GRUB tools in WSL.
param([switch]$Quick)
$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/build.ps1" -NoIso:$Quick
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

$iso = Join-Path $PSScriptRoot 'build/yiadom.iso'
if (-not $Quick -and (Test-Path $iso)) {
    # The disk stays the first hard disk; the CD is on the second IDE channel.
    $boot = @('-cdrom', $iso, '-boot', 'd')
} else {
    if (-not $Quick) { Write-Warning 'No GRUB image, booting the kernel directly instead.' }
    $boot = @('-kernel', "$PSScriptRoot/build/yiadom.elf")
}
& $qemuPath -m 32M -no-reboot -no-shutdown -nic user,model=e1000 @boot -drive "file=$disk,format=raw,index=0,media=disk"
if ($LASTEXITCODE -ne 0) { throw 'QEMU exited with an error.' }

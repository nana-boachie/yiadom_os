# Builds the user programs (user/) and the kernel (src/), which carries the
# programs inside it and installs them into /bin at boot. It is all C99 and
# assembly, compiled by Zig's C compiler with every warning an error.
# By default everything is optimised for size and stripped. Use -Debug for
# an unoptimised kernel with symbols, easier to step through in a debugger.
# It then makes build/yiadom.iso, a CD image that boots through GRUB, using
# grub-mkrescue in WSL; -NoIso skips that (run.ps1 -Quick doesn't need it).
param([switch]$Debug, [switch]$NoIso)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path build/user | Out-Null
    $c99 = @('-target', 'x86-freestanding-none', '-std=c99', '-pedantic', '-ffreestanding',
        '-fno-sanitize=all', '-fno-stack-protector', '-fno-pic', '-mno-sse', '-mno-mmx', '-msoft-float',
        '-fno-asynchronous-unwind-tables', '-fno-unwind-tables', '-Wall', '-Wextra', '-Werror')
    # -Os: favour small code. Separate sections per function and variable let
    # the linker drop anything unused; -s strips symbols; -n stops the linker
    # padding each section out to a page boundary in the file.
    $small = @('-Os', '-ffunction-sections', '-fdata-sections', '-fomit-frame-pointer')
    $link = @('-nostdlib', '-static', '-Wl,--build-id=none')
    $smallLink = @('-Wl,--gc-sections', '-Wl,-s', '-Wl,-n')

    # ---- programs ----------------------------------------------------------
    # Each user/<name>.c becomes /bin/<name>, linked with the shared runtime
    # (sys.c and mem.S) and placed at 0x40000000 by user/user.ld.
    & zig cc @c99 @small -mcpu=i586 -c user/sys.c -o build/sys.o
    if ($LASTEXITCODE -ne 0) { throw 'user/sys.c failed to compile.' }
    & zig cc -target x86-freestanding-none -c user/mem.S -o build/mem.o
    if ($LASTEXITCODE -ne 0) { throw 'user/mem.S failed to assemble.' }
    $programs = @(Get-ChildItem user -Filter *.c | Where-Object { $_.BaseName -ne 'sys' } | ForEach-Object { $_.BaseName })
    foreach ($name in $programs) {
        & zig cc @c99 @small @link @smallLink -mcpu=i586 '-Wl,-T,user/user.ld' "user/$name.c" build/sys.o build/mem.o -o "build/user/$name"
        if ($LASTEXITCODE -ne 0) { throw "Program $name failed to build." }
    }

    # The kernel embeds each program with .incbin, listed in a table that
    # src/process.c reads, with the first line of its source as its help.
    $root = (Get-Location).Path -replace '\\', '/'
    $asm = @('.section .rodata', '.balign 4', '.global builtin_programs, builtin_program_count',
        "builtin_program_count: .long $($programs.Count)", 'builtin_programs:')
    for ($i = 0; $i -lt $programs.Count; $i++) { $asm += ".long name$i, data$i, end$i - data$i, help$i" }
    for ($i = 0; $i -lt $programs.Count; $i++) {
        $doc = Get-Content "user/$($programs[$i]).c" -TotalCount 1
        $doc = "$doc".Trim('/', '*', ' ') -replace '\\', '\\' -replace '"', '\"'
        $asm += "name${i}: .asciz `"$($programs[$i])`""
        $asm += "help${i}: .asciz `"$doc`""
        $asm += "data${i}: .incbin `"$root/build/user/$($programs[$i])`""
        $asm += "end${i}:"
    }
    $asm += '.section .note.GNU-stack,"",@progbits'
    Set-Content -Path build/programs.S -Value $asm -Encoding ascii

    # ---- kernel --------------------------------------------------------------
    $sources = @(Get-ChildItem src -File | Where-Object { $_.Extension -in '.S', '.c' } | ForEach-Object { "src/$($_.Name)" })
    $sources += 'build/programs.S'
    $mode = if ($Debug) { @('-O0', '-g') } else { $small + $smallLink }
    & zig cc @c99 @mode @link -mcpu=i686 -Wno-date-time '-Wl,-T,linker.ld' @sources -o build/yiadom.elf
    if ($LASTEXITCODE -ne 0) { throw 'Kernel compilation failed.' }
    $size = (Get-Item build/yiadom.elf).Length
    $sizes = ($programs | ForEach-Object { "$_ $((Get-Item "build/user/$_").Length) B" }) -join ', '
    Write-Host "Built build/yiadom.elf ($([math]::Round($size / 1024, 1)) KiB) from $($sources.Count) source files"
    if ($programs.Count) { Write-Host "Programs: $sizes" }

    # ---- GRUB boot image ---------------------------------------------------
    # grub-mkrescue only runs on Linux, so it runs in WSL. Only the BIOS
    # (i386-pc) GRUB and the modules the menu needs go in, to keep it small.
    # WSL may print warnings on stderr; they must not stop the build.
    function Invoke-Wsl {
        $saved = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try { & wsl.exe @args 2>$null } finally { $ErrorActionPreference = $saved }
    }
    Remove-Item build/yiadom.iso -ErrorAction SilentlyContinue
    if (-not $NoIso) {
        $env:WSL_UTF8 = '1'
        $hasGrub = (Get-Command wsl.exe -ErrorAction SilentlyContinue) -and
            ((Invoke-Wsl -- sh -c 'command -v grub-mkrescue xorriso mformat | wc -l') -eq '3')
        if (-not $hasGrub) {
            Write-Warning ("No GRUB tools in WSL, so no build/yiadom.iso. In your WSL Linux run:`n" +
                "  sudo pacman -S --needed grub libisoburn mtools   (Arch)`n" +
                "  sudo apt install grub-pc-bin grub-common xorriso mtools   (Ubuntu/Debian)")
        } else {
            New-Item -ItemType Directory -Force -Path build/iso/boot/grub | Out-Null
            Copy-Item build/yiadom.elf build/iso/boot/yiadom.elf
            Copy-Item boot/grub.cfg build/iso/boot/grub/grub.cfg
            Invoke-Wsl --cd $PSScriptRoot -- grub-mkrescue -d /usr/lib/grub/i386-pc -o build/yiadom.iso `
                --install-modules='multiboot normal reboot iso9660 biosdisk configfile' `
                --locales= --fonts= --themes= --compress=xz build/iso
            if (-not (Test-Path build/yiadom.iso)) { throw 'grub-mkrescue failed to make build/yiadom.iso.' }
            Write-Host "Built build/yiadom.iso ($([math]::Round((Get-Item build/yiadom.iso).Length / 1024)) KiB), boots through GRUB"
        }
    }
} finally { Pop-Location }

# Builds the user programs (Rust, in user/) and the kernel, which carries the
# programs inside it and installs them into /bin at boot.
# By default everything is optimised for size and stripped. Use -Debug for
# an unoptimised kernel with symbols, easier to step through in a debugger.
# It then makes build/yiadom.iso, a CD image that boots through GRUB, using
# grub-mkrescue in WSL; -NoIso skips that (run.ps1 -Quick doesn't need it).
param([switch]$Debug, [switch]$NoIso)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path build/user | Out-Null

    # ---- programs ----------------------------------------------------------
    # Each user/<name>.rs (except sys.rs, the shared runtime) becomes
    # /bin/<name>. rustc builds it for a 32-bit x86 without SSE (i586) as a
    # static library, without Rust's standard library; Zig's linker places it
    # at 0x40000000 using user/user.ld.
    $programs = @()
    $rustSources = @(Get-ChildItem user -Filter *.rs | Where-Object { $_.BaseName -ne 'sys' })
    if ($rustSources.Count -and -not (Get-Command rustc -ErrorAction SilentlyContinue)) {
        Write-Warning 'rustc not found: building the kernel without user programs.'
        $rustSources = @()
    }
    foreach ($source in $rustSources) {
        $name = $source.BaseName
        & rustc --edition 2021 --target i586-unknown-linux-gnu --crate-type staticlib `
            --crate-name $name -C opt-level=z -C panic=abort -C lto=fat -C codegen-units=1 `
            -C relocation-model=static -C debuginfo=0 -C overflow-checks=off `
            "user/$name.rs" -o "build/user/lib$name.a"
        if ($LASTEXITCODE -ne 0) { throw "Rust program $name failed to compile." }
        & zig cc -target x86-freestanding-none -mcpu=i586 -nostdlib -static `
            '-Wl,-T,user/user.ld' '-Wl,--gc-sections' '-Wl,-s' '-Wl,-n' '-Wl,-u,_start' '-Wl,--build-id=none' `
            user/mem.S "build/user/lib$name.a" -o "build/user/$name"
        if ($LASTEXITCODE -ne 0) { throw "Program $name failed to link." }
        $programs += $name
    }

    # The kernel embeds each program with .incbin, listed in a table that
    # src/process.c reads, with the first //! line of its source as its help.
    $root = (Get-Location).Path -replace '\\', '/'
    $asm = @('.section .rodata', '.balign 4', '.global builtin_programs, builtin_program_count',
        "builtin_program_count: .long $($programs.Count)", 'builtin_programs:')
    for ($i = 0; $i -lt $programs.Count; $i++) { $asm += ".long name$i, data$i, end$i - data$i, help$i" }
    for ($i = 0; $i -lt $programs.Count; $i++) {
        $doc = (Get-Content "user/$($programs[$i]).rs" | Where-Object { $_ -like '//!*' } | Select-Object -First 1)
        $doc = "$doc".TrimStart('/', '!', ' ') -replace '\\', '\\' -replace '"', '\"'
        $asm += "name${i}: .asciz `"$($programs[$i])`""
        $asm += "help${i}: .asciz `"$doc`""
        $asm += "data${i}: .incbin `"$root/build/user/$($programs[$i])`""
        $asm += "end${i}:"
    }
    $asm += '.section .note.GNU-stack,"",@progbits'
    Set-Content -Path build/programs.S -Value $asm -Encoding ascii

    # ---- kernel --------------------------------------------------------------
    # The kernel is moving from C to Rust a module at a time: src/rust is one
    # crate, built into a static library and linked in with the C files. It
    # exports the functions the C headers declare, so C calls it unchanged.
    if (-not (Get-Command rustc -ErrorAction SilentlyContinue)) { throw 'rustc is needed for the kernel (src/rust).' }
    $rustMode = if ($Debug) { @('-C', 'opt-level=0', '-g') } else {
        @('-C', 'opt-level=z', '-C', 'lto=fat', '-C', 'codegen-units=1', '-C', 'debuginfo=0') }
    $env:YIADOM_BUILT = (Get-Date).ToString('MMM d yyyy HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture)
    & rustc --edition 2021 --target i586-unknown-linux-gnu --crate-type staticlib --crate-name yiadom_kernel `
        -C panic=abort -C relocation-model=static -C overflow-checks=off @rustMode `
        src/rust/lib.rs -o build/libyiadom_kernel.a
    if ($LASTEXITCODE -ne 0) { throw 'The Rust part of the kernel failed to compile.' }

    $sources = @(Get-ChildItem src -File | Where-Object { $_.Extension -in '.S', '.c' } | ForEach-Object { "src/$($_.Name)" })
    $sources += 'build/programs.S'
    $sources += 'build/libyiadom_kernel.a'
    $common = @('-target', 'x86-freestanding-none', '-mcpu=i686', '-std=c99', '-pedantic', '-ffreestanding',
        '-fno-sanitize=all', '-fno-stack-protector', '-fno-pic', '-mno-sse', '-mno-mmx', '-msoft-float',
        '-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
        '-Wall', '-Wextra', '-Werror', '-Wno-date-time', '-nostdlib', '-static', '-Wl,--build-id=none', '-Wl,-T,linker.ld')
    if ($Debug) {
        $mode = @('-O0', '-g')
    } else {
        # -Os: favour small code. Separate sections per function and variable
        # let the linker drop anything unused; -s strips symbols; -n stops the
        # linker padding each section out to a page boundary in the file.
        $mode = @('-Os', '-ffunction-sections', '-fdata-sections', '-fomit-frame-pointer',
            '-Wl,--gc-sections', '-Wl,-s', '-Wl,-n')
    }
    & zig cc @common @mode @sources -o build/yiadom.elf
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

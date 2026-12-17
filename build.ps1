# Builds the kernel. By default it is optimised for size and stripped.
# Use -Debug for an unoptimised build with symbols for debugging.
param([switch]$Debug)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    $sources = @(Get-ChildItem src -File | Where-Object { $_.Extension -in '.S', '.c' } | ForEach-Object { "src/$($_.Name)" })
    $common = @('-target', 'x86-freestanding-none', '-mcpu=i686', '-std=c11', '-ffreestanding',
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
    Write-Host "Built build/yiadom.elf from $($sources.Count) source files ($([math]::Round($size / 1024, 1)) KiB)"
} finally { Pop-Location }

$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & zig cc -target x86-freestanding-none -std=c11 -ffreestanding -fno-sanitize=all -fno-stack-protector -fno-pic -mno-sse -mno-mmx -msoft-float -Wall -Wextra -Werror -O0 -g -nostdlib -static '-Wl,--build-id=none' '-Wl,-T,linker.ld' src/boot.S src/kernel.c src/console.c -o build/yiadom.elf
    if ($LASTEXITCODE -ne 0) { throw 'Kernel compilation failed.' }
    Write-Host 'Built build/yiadom.elf'
} finally { Pop-Location }


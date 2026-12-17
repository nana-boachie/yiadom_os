$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    $sources = @(Get-ChildItem src -File | Where-Object { $_.Extension -in '.S', '.c' } | ForEach-Object { "src/$($_.Name)" })
    & zig cc -target x86-freestanding-none -mcpu=i686 -std=c11 -ffreestanding -fno-sanitize=all -fno-stack-protector -fno-pic -mno-sse -mno-mmx -msoft-float -Wall -Wextra -Werror -O0 -g -nostdlib -static '-Wl,--build-id=none' '-Wl,-T,linker.ld' @sources -o build/yiadom.elf
    if ($LASTEXITCODE -ne 0) { throw 'Kernel compilation failed.' }
    Write-Host "Built build/yiadom.elf from $($sources.Count) source files"
} finally { Pop-Location }

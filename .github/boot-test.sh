#!/usr/bin/env bash
# Boots build/yiadom.elf in QEMU with no screen and checks, from what the
# kernel writes to the serial port, that it reaches the shell prompt without a
# kernel panic. Runs twice: once in text mode and once into the desktop.
# Needs qemu-system-i386 (Ubuntu: sudo apt install qemu-system-x86).
# Usage: .github/boot-test.sh [path/to/yiadom.elf]
set -u
kernel=${1:-build/yiadom.elf}
limit=${BOOT_TIMEOUT:-60}
[ -f "$kernel" ] || { echo "No kernel at $kernel" >&2; exit 2; }

boot() { # name, kernel options, extra QEMU options...
    local name=$1 options=$2
    shift 2
    local log
    log=$(mktemp)
    # "fresh" leaves the disk alone, so no disk image is needed.
    qemu-system-i386 -m 32M -no-reboot -display none -nic user,model=e1000 \
        -kernel "$kernel" -append "$options" -serial "file:$log" "$@" &
    local qemu=$!
    local result=timeout
    for ((i = 0; i < limit * 2; i++)); do
        if grep -q 'KERNEL PANIC' "$log"; then result=panic; break; fi
        if grep -q 'yiadom:/home>' "$log"; then result=ok; break; fi
        if ! kill -0 "$qemu" 2>/dev/null; then result=exited; break; fi
        sleep 0.5
    done
    sleep 1 # let a panic report finish printing
    kill "$qemu" 2>/dev/null
    wait "$qemu" 2>/dev/null
    grep -q 'KERNEL PANIC' "$log" && result=panic

    echo "::group::$name boot log"
    tr -d '\r' < "$log"
    echo
    echo "::endgroup::"
    rm -f "$log"
    case $result in
        ok) echo "$name: reached the shell prompt" ;;
        panic) echo "::error::$name: the kernel panicked while booting"; return 1 ;;
        exited) echo "::error::$name: QEMU stopped before the shell prompt (a triple fault resets the PC)"; return 1 ;;
        *) echo "::error::$name: no shell prompt after ${limit}s"; return 1 ;;
    esac
}

status=0
boot 'Text mode' 'text fresh' || status=1
boot 'Desktop' 'fresh' -vga std || status=1
if ! [ "$status" = 0 ]; then exit 1; fi

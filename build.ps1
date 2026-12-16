$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -std=gnu11 -Os -g -Wall -Wextra -Werror -ffreestanding -fdata-sections -ffunction-sections -nostdlib -T discovery.ld '-Wl,--gc-sections,-Map=Greenhouse22.map' startup.c board.c main.c -o Greenhouse22.elf
    if ($LASTEXITCODE -ne 0) { throw 'ARM build failed' }
    arm-none-eabi-objcopy -O ihex Greenhouse22.elf Greenhouse22.hex
    if ($LASTEXITCODE -ne 0) { throw 'HEX conversion failed' }
    arm-none-eabi-size Greenhouse22.elf
    if ($LASTEXITCODE -ne 0) { throw 'Size check failed' }
} finally {
    Pop-Location
}


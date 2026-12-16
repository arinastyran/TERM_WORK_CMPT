param(
    [switch]$Hla
)

$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    if (!(Test-Path -LiteralPath 'Greenhouse22.hex')) { throw 'Greenhouse22.hex is missing.' }
    $interface = 'interface/stlink.cfg'
    if ($Hla) { $interface = 'interface/stlink-hla.cfg' }
    $script = 'adapter speed 1000; init; flash probe 0; set id [lindex [read_memory 0xE0042000 32 1] 0]; if {($id & 0xFFF) != 0x413} { shutdown error }; program Greenhouse22.hex verify reset exit'
    openocd -f $interface -f target/stm32f4x.cfg -c $script
    if ($LASTEXITCODE -ne 0) { throw 'Flash or verify failed. Check the OpenOCD log.' }
} finally {
    Pop-Location
}


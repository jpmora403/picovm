# Flash a .uf2 to a Raspberry Pi Pico / Pico 2 from Windows.
# If the board isn't already in BOOTSEL mode, it is rebooted into it by
# opening its USB serial port at 1200 baud (supported by SDK firmware built
# with pico_enable_stdio_usb).
param([Parameter(Mandatory)][string]$Uf2)
$ErrorActionPreference = 'Stop'

function Find-BootDrive {
    Get-Volume | Where-Object { $_.FileSystemLabel -in 'RP2350', 'RPI-RP2' -and $_.DriveLetter } |
        Select-Object -First 1
}

$vol = Find-BootDrive
if (-not $vol) {
    $ports = @()
    foreach ($dev in Get-CimInstance Win32_PnPEntity) {
        if ($dev.PNPDeviceID -like 'USB\VID_2E8A*' -and $dev.Name -match '\((COM\d+)\)') {
            $ports += $Matches[1]
        }
    }
    if (-not $ports) {
        Write-Host "No Pico found: no BOOTSEL drive and no Pico COM port. Hold BOOTSEL while plugging it in (needed for the first flash)." -ForegroundColor Red; exit 1
    }
    foreach ($port in $ports) {
        Write-Host "Rebooting Pico on $port into BOOTSEL..."
        try {
            $sp = New-Object System.IO.Ports.SerialPort $port, 1200
            $sp.Open()
            $sp.Close()
        } catch { }   # the port vanishes as the board reboots
    }
    for ($i = 0; $i -lt 40 -and -not $vol; $i++) {
        Start-Sleep -Milliseconds 250
        $vol = Find-BootDrive
    }
    if (-not $vol) { Write-Host "Pico did not appear as a BOOTSEL drive. Hold BOOTSEL while plugging it in and retry." -ForegroundColor Red; exit 1 }
}

$dest = "$($vol.DriveLetter):\"
Write-Host "Copying $(Split-Path $Uf2 -Leaf) to $dest ($($vol.FileSystemLabel))..."
try {
    Copy-Item -LiteralPath $Uf2 -Destination $dest
} catch {
    # The board reboots as soon as the image is written, which can make the copy report an error.
    if (Find-BootDrive) { throw }
}
Write-Host "Done."

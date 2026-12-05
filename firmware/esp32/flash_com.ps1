param(
    [string]$Port = "",
    [switch]$MonitorOnly,
    [int]$MonitorSeconds = 0,
    # Scripted bring-up menu test: keys are sent one by one after -SendDelayMs,
    # -SendGapMs apart. A space only waits one extra gap, '|' sends Enter (CR).
    # Example: -SendKeys "c4f+-m"   or   -SendKeys "nOma Kamer|"
    [string]$SendKeys = "",
    [int]$SendDelayMs = 8000,
    [int]$SendGapMs = 2000
)

$ErrorActionPreference = "Stop"
$BuildDir = Join-Path $PSScriptRoot "build-louder_esp32"

if ([string]::IsNullOrWhiteSpace($Port)) {
    $Detected = Get-CimInstance Win32_PnPEntity |
        Where-Object { $_.Name -match 'CH340|CP210|USB-SERIAL|USB JTAG.*\(COM\d+\)' } |
        Select-Object -First 1
    if ($Detected -and ($Detected.Name -match '\((COM\d+)\)')) {
        $Port = $Matches[1]
        Write-Host "Auto-detected ESP32 op $Port ($($Detected.Name))" -ForegroundColor Green
    } else {
        throw "Geen CH340/ESP32 COM-poort gevonden. Geef -Port COMx mee."
    }
}

function Invoke-Esptool([string[]]$EsptoolArgs) {
    $PioPy  = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"
    $PioEsp = Join-Path $env:USERPROFILE ".platformio\packages\tool-esptoolpy\esptool.py"

    if ((Test-Path $PioPy) -and (Test-Path $PioEsp)) {
        & $PioPy $PioEsp @EsptoolArgs
    } else {
        & python -m esptool @EsptoolArgs
    }
    if ($LASTEXITCODE -ne 0) {
        throw "esptool faalde met exitcode $LASTEXITCODE"
    }
}

if (-not $MonitorOnly) {
    $Bootloader = Join-Path $BuildDir "bootloader\bootloader.bin"
    $PartTable  = Join-Path $BuildDir "partition_table\partition-table.bin"
    $AppBin     = Join-Path $BuildDir "uhura_esp32.bin"

    if (-not (Test-Path $AppBin)) {
        throw "Firmware nog niet gebouwd: $AppBin ontbreekt. Draai eerst 'pixi run esp-build-louder' in WSL."
    }

    Write-Host "Flashing Sonocotta Louder-ESP32 op $Port..." -ForegroundColor Cyan
    Invoke-Esptool @(
        "--chip", "esp32",
        "-p", $Port,
        "-b", "460800",
        "--before", "default_reset",
        "--after", "hard_reset",
        "write_flash",
        "--flash_mode", "keep",
        "--flash_size", "keep",
        "--flash_freq", "keep",
        "0x1000",  $Bootloader,
        "0x8000",  $PartTable,
        "0x10000", $AppBin
    )
}

Write-Host "`nSeriele monitor gestart op $Port (115200 baud):" -ForegroundColor Green
$Serial = New-Object System.IO.Ports.SerialPort $Port, 115200, None, 8, One
$Serial.Encoding = [System.Text.Encoding]::UTF8
$Serial.DtrEnable = $false
$Serial.RtsEnable = $false
$Serial.ReadTimeout = 200
$Serial.Open()

try {
    # Clean hardware reset pulse via Q1 (DTR#=HIGH, RTS#=LOW for 50ms -> MCU_RST) so boot log starts from byte 0
    $Serial.DtrEnable = $false
    $Serial.RtsEnable = $true
    Start-Sleep -Milliseconds 50
    $Serial.RtsEnable = $false
    $Serial.DiscardInBuffer()

    $Deadline = if ($MonitorSeconds -gt 0) { (Get-Date).AddSeconds($MonitorSeconds) } else { [DateTime]::MaxValue }

    # Interactive key forwarding only with a real console (not when stdin is redirected,
    # e.g. when started from WSL/CI): then [Console]::KeyAvailable would throw.
    $Interactive = -not [Console]::IsInputRedirected
    if ($Interactive) {
        Write-Host "Toetsen worden doorgestuurd naar de ESP32 (Ctrl+C = stoppen)." -ForegroundColor DarkGray
    }
    $KeyQueue = $SendKeys.ToCharArray()
    $KeyIndex = 0
    $NextKeyAt = (Get-Date).AddMilliseconds($SendDelayMs)

    while ((Get-Date) -lt $Deadline) {
        if ($KeyIndex -lt $KeyQueue.Length -and (Get-Date) -ge $NextKeyAt) {
            $K = $KeyQueue[$KeyIndex]
            if ($K -eq '|') {
                Write-Host ">>> toets [Enter]" -ForegroundColor Yellow
                $Serial.Write("`r")
            } elseif ($K -ne ' ') {
                Write-Host ">>> toets [$K]" -ForegroundColor Yellow
                $Serial.Write([string]$K)
            }
            $KeyIndex++
            $NextKeyAt = (Get-Date).AddMilliseconds($SendGapMs)
        }
        if ($Interactive) {
            while ([Console]::KeyAvailable) {
                $Key = [Console]::ReadKey($true)
                $Serial.Write([string]$Key.KeyChar)
            }
        }
        try {
            $Line = $Serial.ReadLine()
            Write-Host $Line.TrimEnd("`r")
        } catch [TimeoutException] {
            # Keep loop responsive (200 ms) for key forwarding
        }
    }
} finally {
    if ($Serial.IsOpen) { $Serial.Close() }
}

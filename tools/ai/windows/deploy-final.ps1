$ErrorActionPreference = 'Stop'
$out = 'C:\Users\nhg\deploy-final.out'
function W { param($s) Add-Content -Path $out -Value ("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $s) -Encoding UTF8 }
Set-Content -Path $out -Value "=== DEPLOY FINAL (core + gui) ===" -Encoding UTF8

$zip = 'C:\Users\nhg\deskflow-final.zip'
$extract = 'C:\Users\nhg\_dfx_final'
$coreDst = 'C:\Program Files\Deskflow\deskflow-core.exe'
$guiDst = 'C:\Program Files\Deskflow\deskflow.exe'

try {
    W "stopping gui + core"
    Stop-ScheduledTask -TaskName deskflowgui -ErrorAction SilentlyContinue
    Stop-ScheduledTask -TaskName deskflowcore -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2
    Get-Process -Name deskflow,deskflow-core -ErrorAction SilentlyContinue | ForEach-Object {
      W ("stopping " + $_.Name + " pid " + $_.Id)
      Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Seconds 3

    if (Test-Path 'C:\Users\nhg\core-interactive.log') {
      Copy-Item 'C:\Users\nhg\core-interactive.log' 'C:\Users\nhg\core-interactive.before-final.log' -Force
      W "core log archived"
    }

    if (Test-Path $extract) { Remove-Item -Recurse -Force $extract }
    Expand-Archive -Path $zip -DestinationPath $extract -Force
    W "extracted"

    $coreSrc = Get-ChildItem -Path $extract -Recurse -Filter 'deskflow-core.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    $guiSrc = Get-ChildItem -Path $extract -Recurse -Filter 'deskflow.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $coreSrc) { throw "deskflow-core.exe not found in zip" }
    if (-not $guiSrc) { throw "deskflow.exe not found in zip" }

    $coreHash = (Get-FileHash $coreSrc.FullName -Algorithm SHA256).Hash.ToLower()
    $guiHash = (Get-FileHash $guiSrc.FullName -Algorithm SHA256).Hash.ToLower()
    W ("new core hash: " + $coreHash)
    W ("new gui hash: " + $guiHash)

    if (-not (Test-Path 'C:\Program Files\Deskflow\deskflow-core.exe.bak-before-final')) {
      Copy-Item $coreDst 'C:\Program Files\Deskflow\deskflow-core.exe.bak-before-final' -Force; W "core backup created"
    }
    if (-not (Test-Path 'C:\Program Files\Deskflow\deskflow.exe.bak-before-final')) {
      Copy-Item $guiDst 'C:\Program Files\Deskflow\deskflow.exe.bak-before-final' -Force; W "gui backup created"
    }

    Copy-Item $coreSrc.FullName $coreDst -Force
    Copy-Item $guiSrc.FullName $guiDst -Force
    W ("dst core hash: " + (Get-FileHash $coreDst -Algorithm SHA256).Hash.ToLower())
    W ("dst gui hash: " + (Get-FileHash $guiDst -Algorithm SHA256).Hash.ToLower())
    W "BINARIES_REPLACED"

    Start-ScheduledTask -TaskName deskflowcore
    W "deskflowcore started"
    Start-Sleep -Seconds 12
    Start-ScheduledTask -TaskName deskflowgui
    W "deskflowgui started"
    Start-Sleep -Seconds 15

    Get-Process -Name deskflow,deskflow-core -ErrorAction SilentlyContinue | ForEach-Object {
      W ($_.Name + " PID=" + $_.Id + " Session=" + $_.SessionId)
    }
    $conn = Get-NetTCPConnection -State Established -ErrorAction SilentlyContinue | Where-Object { $_.RemotePort -eq 24800 }
    if ($conn) {
      foreach ($c in $conn) { W ("CONNECTED local=" + $c.LocalAddress + ':' + $c.LocalPort + " remote=" + $c.RemoteAddress + ':' + $c.RemotePort) }
    } else { W "NO_CONNECTION" }
    W "DEPLOY_OK"
} catch {
    W ("ERROR: " + $_.Exception.Message)
    try { Start-ScheduledTask -TaskName deskflowcore -ErrorAction SilentlyContinue; W "auto-restarted core after error" } catch {}
}

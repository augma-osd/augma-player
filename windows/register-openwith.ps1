$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'augma-player-ui.exe'
if (!(Test-Path -LiteralPath $exe)) { throw "Player not found: $exe" }
$classes = 'HKCU:\Software\Classes'
$progid = Join-Path $classes 'AugmaPlayer.Media'
New-Item -Path "$progid\shell\open\command" -Force | Out-Null
Set-Item -Path $progid -Value 'Augma Player media'
Set-Item -Path "$progid\shell\open\command" -Value "`"$exe`" `"%1`""
foreach ($extension in '.mmts', '.tlv', '.m2ts', '.ts') {
    $key = Join-Path $classes "$extension\OpenWithProgids"
    New-Item -Path $key -Force | Out-Null
    New-ItemProperty -Path $key -Name 'AugmaPlayer.Media' -PropertyType None -Value ([byte[]]@()) -Force | Out-Null
}

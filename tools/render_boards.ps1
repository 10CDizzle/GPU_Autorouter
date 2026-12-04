<#
.SYNOPSIS
    Routes every test board with RouteBoard and writes before/after images.

.DESCRIPTION
    For each tests/pcb_files/**/*.kicad_pcb this runs RouteBoard (board's own
    design rules), which writes <name>_before.svg and <name>_after.svg, and then
    converts both to PNG with headless Chrome or Edge if one is installed.
    A summary of every run is written to summary.txt in the output folder.

.EXAMPLE
    ./tools/render_boards.ps1
    ./tools/render_boards.ps1 -Filter Thermal -OutDir C:/temp/routes
#>
param(
    [string]$RouteBoard = "$PSScriptRoot/../build/windows-msvc-debug/bin/Release/RouteBoard.exe",
    [string]$OutDir = "$PSScriptRoot/../build/route_images",
    [string]$Filter = ""
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path $RouteBoard)) {
    throw "RouteBoard not found at $RouteBoard. Build it first: cmake --build build/windows-msvc-debug --config Release --target RouteBoard"
}
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$browser = @(
    "$env:ProgramFiles\Google\Chrome\Application\chrome.exe",
    "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe",
    "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe"
) | Where-Object { Test-Path $_ } | Select-Object -First 1

$summary = @()
$boards = Get-ChildItem "$PSScriptRoot/../tests/pcb_files" -Recurse -Filter *.kicad_pcb | Where-Object { $_.Name -like "*$Filter*" }
foreach ($board in $boards) {
    Write-Host "Routing $($board.Name)..."
    $output = & $RouteBoard $board.FullName --out-dir $OutDir 2>&1 | Where-Object { $_ -notmatch '^\s+(Pass|Grid|Building|Starting|Added|Final|Routed)' }
    $summary += $output + ''
    $output | Where-Object { $_ -match '^(Result|Check):' } | ForEach-Object { Write-Host "  $_" }
}
$summary | Set-Content "$OutDir/summary.txt"

if ($browser) {
    $profile = Join-Path $OutDir '.browser-profile'
    foreach ($svg in Get-ChildItem $OutDir -Filter *.svg) {
        if ((Get-Content $svg.FullName -TotalCount 1) -match 'width="(\d+)" height="(\d+)"') {
            $png = [IO.Path]::ChangeExtension($svg.FullName, '.png')
            $url = 'file:///' + ($svg.FullName -replace '\\', '/')
            Start-Process -FilePath $browser -Wait -WindowStyle Hidden -ArgumentList @(
                '--headless=new', '--disable-gpu', '--hide-scrollbars', '--no-first-run',
                "--user-data-dir=$profile", "--screenshot=$png", "--window-size=$($Matches[1]),$($Matches[2])", $url)
        }
    }
    Remove-Item -Recurse -Force $profile -ErrorAction SilentlyContinue
} else {
    Write-Warning 'Chrome/Edge not found: only SVG images were written (open them in any browser).'
}
Write-Host "Images and summary in $OutDir"

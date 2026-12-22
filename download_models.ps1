# Downloads a model of the AI Voice block next to this script: the human one (2.3 GB), or the quick one (570 MB).
# Files that are already there are kept, a broken download goes on where it stopped.
param([switch]$Quick, [string]$Folder = $PSScriptRoot)
$ErrorActionPreference = 'Stop'

$name, $list = if ($Quick) { 'voice_model', 'download_voice_model.cmake' } else { 'human_model', 'download_human_model.cmake' }
$text = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot $list)
$base = [regex]::Match($text, 'set\(BASE (\S+)\)').Groups[1].Value
$target = Join-Path $Folder $name

function Test-Download($path, $hash) { (Test-Path -LiteralPath $path) -and (Get-FileHash -LiteralPath $path).Hash -eq $hash }

foreach ($match in [regex]::Matches($text, '(?m)^\s+(\S+) ([0-9a-f]{64})\s*$')) {
    $file, $hash = $match.Groups[1].Value, $match.Groups[2].Value
    $path = Join-Path $target $file
    if (Test-Download $path $hash) { Write-Host "Already there: $file"; continue }
    Write-Host "Downloading $file"
    New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    curl.exe --fail --location --retry 3 --continue-at - --output "$path.part" "$base/$file"
    if ($LASTEXITCODE -ne 0) { throw "The download of $file failed. Run this again to go on." }
    if (-not (Test-Download "$path.part" $hash)) { Remove-Item -LiteralPath "$path.part"; throw "$file arrived damaged. Run this again." }
    Move-Item -Force -LiteralPath "$path.part" $path
}
if ($Quick) { curl.exe --fail --silent --location --output (Join-Path $target 'NOTICE') "$base/NOTICE" }
Write-Host "Done. Choose the voice file again in the AI Voice block, or restart the app."

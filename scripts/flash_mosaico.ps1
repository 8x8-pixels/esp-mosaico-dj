param([string]$Port, [switch]$DryRun)

$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/flash.ps1" -Board mosaico -Port $Port -DryRun:$DryRun
exit $LASTEXITCODE

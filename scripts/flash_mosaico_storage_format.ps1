param([string]$Port, [switch]$ConfirmErase, [switch]$DryRun)

$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/flash.ps1" -Board mosaico -Port $Port -StorageFormat `
    -ConfirmErase:$ConfirmErase -DryRun:$DryRun
exit $LASTEXITCODE

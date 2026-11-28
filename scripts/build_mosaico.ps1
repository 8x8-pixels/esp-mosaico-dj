$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/build.ps1" -Board mosaico
exit $LASTEXITCODE

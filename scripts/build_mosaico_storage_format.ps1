$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/build.ps1" -Board mosaico -StorageFormat
exit $LASTEXITCODE

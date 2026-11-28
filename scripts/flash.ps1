param(
    [ValidateSet('mosaico')][string]$Board = 'mosaico',
    [string]$Port,
    [switch]$DryRun,
    [switch]$StorageFormat,
    [switch]$ConfirmErase
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$variant = if ($StorageFormat) { 'mosaico_storage_format' } else { $Board }
if ($StorageFormat -and $Board -ne 'mosaico') { throw '-StorageFormat requires -Board mosaico.' }
if ($StorageFormat -and -not $ConfirmErase) {
    throw 'Storage-format firmware can erase the entire onboard NAND. Pass -ConfirmErase explicitly.'
}
$localConfig = Join-Path $projectRoot '.local/ports.json'
if (-not $Port -and (Test-Path -LiteralPath $localConfig)) {
    $ports = Get-Content -Raw -LiteralPath $localConfig | ConvertFrom-Json
    $Port = $ports.$variant
}
if ($Port -notmatch '^COM[1-9][0-9]*$') {
    throw "Specify -Port COMx or set '$variant' in .local/ports.json. No port is selected automatically."
}
$buildPath = Join-Path $projectRoot "build/$variant"
$descriptionPath = Join-Path $buildPath 'project_description.json'
$description = Get-Content -Raw -LiteralPath $descriptionPath | ConvertFrom-Json
if ($description.project_name -ne 'djlink_sync_probe' -or $description.target -ne 'esp32s31') {
    throw 'Unexpected firmware project or target.'
}
$cache = Get-Content -Raw -LiteralPath (Join-Path $buildPath 'CMakeCache.txt')
if ($cache -notmatch "(?m)^DJLINK_BOARD:[^=]+=$Board\r?$") { throw 'Board build configuration mismatch.' }
$flashConfig = Get-Content -Raw -LiteralPath (Join-Path $buildPath 'flasher_args.json') | ConvertFrom-Json
foreach ($fileProperty in $flashConfig.flash_files.PSObject.Properties) {
    if (-not (Test-Path -LiteralPath (Join-Path $buildPath $fileProperty.Value) -PathType Leaf)) {
        throw "Missing flash artifact: $($fileProperty.Value)"
    }
}
$pythonPath = "$env:USERPROFILE/.espressif/python_env/idf6.2_mosaico_py3.10_env/Scripts/python.exe"
$flashArguments = @('-m', 'esptool', '--chip', 'esp32s31', '-p', $Port,
    '--before', 'no-reset', '--after', 'watchdog-reset', 'write-flash', '@flash_args')
Write-Host "Flash board=$Board variant=$variant port=$Port from $buildPath"
if ($DryRun) {
    Write-Host "Dry run: $pythonPath $($flashArguments -join ' ')"
    exit 0
}
Write-Host 'Enter ROM Download Mode manually (POWER + BOOT), then use its USB download COM port. Close serial monitors.'
Write-Host 'The Extension UART0 console port is a separate connection from the normal Mosaico USB download path.'
Push-Location -LiteralPath $buildPath
try {
    & $pythonPath @flashArguments
    $flashExitCode = $LASTEXITCODE
} finally { Pop-Location }
exit $flashExitCode

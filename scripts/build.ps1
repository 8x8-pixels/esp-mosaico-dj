param(
    [ValidateSet('mosaico')]
    [string]$Board = 'mosaico',
    [switch]$LoadDiagnostics,
    [switch]$GuiCostSampling,
    [switch]$SyncFixedRate,
    [switch]$StorageFormat
)

$ErrorActionPreference = 'Stop'
$projectRoot = (Split-Path -Parent $PSScriptRoot).Replace('\', '/')
$idfPath = 'C:/Espressif/frameworks/esp-idf-mosaico'
$pythonPath = "$env:USERPROFILE/.espressif/python_env/idf6.2_mosaico_py3.10_env/Scripts/python.exe"
$expectedCommit = '26dd2948925d44f41e3bb614fb044b7a0839a242'
$actualCommit = & git -C $idfPath rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actualCommit -ne $expectedCommit) {
    throw "SDK commit mismatch: expected $expectedCommit, got $actualCommit"
}
$sdkChanges = & git -C $idfPath status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0 -or $sdkChanges) { throw 'SDK tracked files are modified.' }
Remove-Item Env:MSYSTEM -ErrorAction SilentlyContinue
$env:IDF_PATH = $idfPath
$env:PYTHONUTF8 = '1'
$exports = & $pythonPath "$idfPath/tools/idf_tools.py" export --format key-value
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
foreach ($entry in $exports) {
    if ($entry -match '^([A-Z_]+)=(.*)$') {
        $exportName = $Matches[1]
        $exportValue = $Matches[2]
        if ($exportName -eq 'PATH') { $exportValue = $exportValue.Replace('%PATH%', $env:PATH) }
        [Environment]::SetEnvironmentVariable($exportName, $exportValue, 'Process')
    } else { Write-Host $entry }
}
$env:IDF_PYTHON_ENV_PATH = Split-Path -Parent (Split-Path -Parent $pythonPath)
$env:IDF_TARGET = 'esp32s31'
# The SDK emits bare gcc-ar/gcc-ranlib commands even when gcc itself is cached
# with an absolute path. Pin their directory in the child process environment.
$targetCompiler = Get-Command riscv32-esp-elf-gcc.exe -CommandType Application -ErrorAction SilentlyContinue
$targetCompilerPath = if ($targetCompiler) { $targetCompiler.Source } else { $null }
if (-not $targetCompilerPath) {
    # An existing build can compile via cached absolute gcc while PATH has lost
    # the sibling archive tools. Recover that exact installed toolchain.
    $compilerFiles = Get-ChildItem -Path "$projectRoot/build/*/CMakeFiles/*/CMakeCCompiler.cmake" -File -ErrorAction SilentlyContinue
    foreach ($compilerFile in $compilerFiles) {
        $compilerInfo = Get-Content -Raw -LiteralPath $compilerFile.FullName
        if ($compilerInfo -match '(?m)^set\(CMAKE_C_COMPILER "([^"]*riscv32-esp-elf-gcc\.exe)"\)') {
            if (Test-Path -LiteralPath $Matches[1] -PathType Leaf) { $targetCompilerPath = $Matches[1]; break }
        }
    }
}
if (-not $targetCompilerPath) { throw 'RISC-V compiler not found after SDK environment export.' }
$targetToolBin = Split-Path -Parent $targetCompilerPath
foreach ($toolName in @('riscv32-esp-elf-gcc-ar.exe', 'riscv32-esp-elf-gcc-ranlib.exe')) {
    if (-not (Test-Path -LiteralPath (Join-Path $targetToolBin $toolName) -PathType Leaf)) {
        throw "Missing archive tool '$toolName' beside compiler '$targetCompilerPath'."
    }
}
$env:PATH = "$targetToolBin;$env:PATH"
Write-Host "Target toolchain: $targetToolBin (gcc, gcc-ar, gcc-ranlib)"
$selectedBoards = @($Board)
if ($GuiCostSampling -and ($Board -ne 'mosaico' -or $StorageFormat -or $SyncFixedRate)) {
    throw '-GuiCostSampling requires ordinary Mosaico.'
}
if ($StorageFormat -and ($Board -ne 'mosaico')) {
    throw '-StorageFormat requires -Board mosaico.'
}
foreach ($selectedBoard in $selectedBoards) {
    $variant = $selectedBoard
    $boardDefaults = "$projectRoot/boards/$selectedBoard/sdkconfig.defaults"
    $extraDefaults = @()
    if ($LoadDiagnostics) {
        if ($selectedBoard -ne 'mosaico' -or $StorageFormat) { throw '-LoadDiagnostics requires ordinary Mosaico.' }
        $extraDefaults += "$projectRoot/boards/mosaico/sdkconfig.load_diagnostics.defaults"
    }
    if ($selectedBoard -eq 'mosaico' -and $StorageFormat) {
        $variant = 'mosaico_storage_format'
        $extraDefaults += "$projectRoot/boards/mosaico/sdkconfig.storage_format.defaults"
    }
    if ($SyncFixedRate) {
        if ($StorageFormat) { throw "-SyncFixedRate cannot be combined with -StorageFormat." }
        $variant += "_sync_fixed_rate"
    }
    $buildPath = "$projectRoot/build/$variant"
    $defaultsList = @("$projectRoot/apps/sync_probe/sdkconfig.defaults", $boardDefaults) + $extraDefaults
    $defaults = $defaultsList -join ';'
    $configText = (Get-Content -Raw -LiteralPath "$projectRoot/apps/sync_probe/sdkconfig.defaults") +
        (Get-Content -Raw -LiteralPath $boardDefaults)
    foreach ($extraDefault in $extraDefaults) {
        $configText += Get-Content -Raw -LiteralPath $extraDefault
    }
    $hashProvider = [System.Security.Cryptography.SHA256]::Create()
    try {
        $configHash = [BitConverter]::ToString($hashProvider.ComputeHash([Text.Encoding]::UTF8.GetBytes($configText))).Replace('-', '').Substring(0, 16)
    } finally { $hashProvider.Dispose() }
    $configPath = "$buildPath/sdkconfig.$configHash"
    & $pythonPath "$idfPath/tools/idf.py" --preview -C "$projectRoot/apps/sync_probe" `
        -B $buildPath -D "SDKCONFIG=$configPath" -D "SDKCONFIG_DEFAULTS=$defaults" `
        -D "DJLINK_BOARD=$selectedBoard" -D "DJLINK_SYNC_FIXED_RATE=$([int][bool]$SyncFixedRate)" `
        -D "DJLINK_GUI_COST_SAMPLING=$([int][bool]$GuiCostSampling)" reconfigure build
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
exit 0

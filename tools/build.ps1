param([string]$IdfPath=$env:IDF_PATH,[string]$ToolsPath=$env:IDF_TOOLS_PATH,[string]$BuildDirectory='build',[string[]]$IdfArguments=@('build'),[string]$ProjectDirectory)
$ErrorActionPreference='Stop'
$cameraProject=Split-Path -Parent $PSScriptRoot
if (-not $IdfPath) {
    $candidate=Join-Path $cameraProject '..\..\tmp\poe-camera-reference\esp-idf-v5.5.3'
    if (Test-Path -LiteralPath $candidate) { $IdfPath=(Resolve-Path -LiteralPath $candidate).Path }
}
if (-not $ToolsPath) {
    $candidate=Join-Path $cameraProject '..\..\tmp\poe-camera-reference\idf-tools'
    if (Test-Path -LiteralPath $candidate) { $ToolsPath=(Resolve-Path -LiteralPath $candidate).Path }
}
if (-not $IdfPath -or -not $ToolsPath) { throw 'Set IDF_PATH and IDF_TOOLS_PATH, or pass -IdfPath and -ToolsPath.' }
$env:IDF_PATH=$IdfPath
$env:IDF_TOOLS_PATH=$ToolsPath
$cameraPython=Join-Path $ToolsPath 'python_env\idf5.5_py3.11_env\Scripts\python.exe'
if (-not (Test-Path -LiteralPath $cameraPython)) { throw 'Install the ESP-IDF 5.5 Python environment first.' }
$env:Path=(Split-Path -Parent $cameraPython)+';'+$env:Path
if (-not $ProjectDirectory) { $ProjectDirectory=$cameraProject }
Push-Location -LiteralPath $ProjectDirectory
try {
    $ErrorActionPreference='Continue' # ESP-IDF activation writes progress to stderr.
    & (Join-Path $IdfPath 'export.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'ESP-IDF environment export failed.' }
    & $cameraPython (Join-Path $IdfPath 'tools\idf.py') -B $BuildDirectory @IdfArguments
    if ($LASTEXITCODE -ne 0) { throw "ESP-IDF failed with exit code $LASTEXITCODE" }
} finally { Pop-Location }

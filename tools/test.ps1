param([string]$Python='')
$ErrorActionPreference='Stop'
$cameraProject=Split-Path -Parent $PSScriptRoot
$build=Join-Path $cameraProject 'build-host'
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'MSVC Build Tools are required for the native tests on Windows.' }
$vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC Build Tools are required for the native tests on Windows.' }
$vcvars=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$vcSetup=@('@echo off',('set "PATH='+(Split-Path -Parent $vswhere)+';%PATH%"'),
    ('call "'+$vcvars+'" >nul'),'if errorlevel 1 exit /b %errorlevel%',('cd /d "'+$build+'"'))
$batch=Join-Path $build 'compile.cmd'
$lines=$vcSetup+@(
    ('cl /nologo /std:c11 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I"'+$cameraProject+'\tests\fake" /I"'+$cameraProject+'\main" /I"'+$cameraProject+'\components\robotcam_audio" "'+$cameraProject+'\tests\native_test.c" "'+$cameraProject+'\tests\fake_os.c" "'+$cameraProject+'\main\frame_wire.c" "'+$cameraProject+'\main\frame_store.c" "'+$cameraProject+'\components\robotcam_audio\audio_wav.c" /Fe:native_test.exe'),
    'exit /b %errorlevel%')
$lines | Set-Content -LiteralPath $batch -Encoding Ascii
& cmd.exe /d /c $batch
if ($LASTEXITCODE -ne 0) { throw 'Native compilation failed' }
foreach($transport in @('jpeg','h264')) {
    & (Join-Path $build 'native_test.exe') $transport $build
    if ($LASTEXITCODE -ne 0) { throw "Native test failed: $transport" }
}
$usbBatch=Join-Path $build 'compile-usb.cmd'
$usbLines=$vcSetup+@(
    ('cl /nologo /std:c11 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I"'+$cameraProject+'\tests\fake" /I"'+$cameraProject+'\main" /I"'+$cameraProject+'\vendor\usb_device_uvc\include" "'+$cameraProject+'\tests\usb_test.c" "'+$cameraProject+'\tests\fake_os.c" "'+$cameraProject+'\main\webcam.c" "'+$cameraProject+'\main\frame_store.c" /Fe:usb_test.exe'),
    'exit /b %errorlevel%')
$usbLines | Set-Content -LiteralPath $usbBatch -Encoding Ascii
& cmd.exe /d /c $usbBatch
if ($LASTEXITCODE -ne 0) { throw 'USB adapter native compilation failed' }
& (Join-Path $build 'usb_test.exe')
if ($LASTEXITCODE -ne 0) { throw 'USB adapter native test failed' }
if (-not $Python) {
    $candidate=Join-Path $cameraProject '..\..\.venv\Scripts\python.exe'
    if (Test-Path -LiteralPath $candidate) { $Python=$candidate } else { $Python='python' }
}
$cameraPythonCommand=Get-Command $Python -ErrorAction Stop
$ErrorActionPreference='Continue' # unittest progress is stderr; inspect its exit code explicitly.
& $cameraPythonCommand.Source -m unittest discover -s (Join-Path $cameraProject 'tests') -v
if ($LASTEXITCODE -ne 0) { throw 'Host protocol tests failed' }

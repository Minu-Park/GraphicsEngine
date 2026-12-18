param(
    [Parameter(Mandatory)][ValidateSet('install', 'probe')][string] $Stage
)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:RUNNER_TEMP 'ge-windows-qt-vtk'

if ($Stage -eq 'install') {
    New-Item -ItemType Directory -Path $root | Out-Null
    $mamba = Join-Path $root 'micromamba.exe'
    $bootstrap = 'https://github.com/mamba-org/micromamba-releases/releases/download/2.10.0-0/micromamba-win-64'
    Invoke-WebRequest -Uri $bootstrap -OutFile $mamba -MaximumRetryCount 2 -RetryIntervalSec 2
    $bootstrapSha = 'f8b4284bd4eb1134122eaf93b3ea6c7be567e596de5829e1a6f478e34e41974a'
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $mamba).Hash -ne $bootstrapSha) {
        throw 'Unexpected micromamba executable digest'
    }
    $lock = Join-Path $PSScriptRoot 'windows-qt-vtk-explicit.txt'
    $entries = @(Get-Content -LiteralPath $lock | Where-Object { $_ -notmatch '^\s*(#|$)' })
    if ($entries.Count -lt 2 -or $entries[0] -cne '@EXPLICIT') {
        throw 'The Windows Qt/VTK manifest must be an explicit lock, not a solver input'
    }
    $packages = $entries[1..($entries.Count - 1)]
    if (!$packages.Count -or @($packages | Where-Object {
        $_ -cnotmatch '^https://conda\.anaconda\.org/conda-forge/(win-64|noarch)/[A-Za-z0-9_.+-]+\.(conda|tar\.bz2)#[a-f0-9]{64}$'
    }).Count) {
        throw 'The Windows SDK lock must contain only public conda-forge binaries with SHA-256 digests'
    }
    $env:MAMBA_ROOT_PREFIX = Join-Path $root 'mamba'
    $prefix = Join-Path $root 'prefix'
    & $mamba create --yes --no-rc --prefix $prefix --file $lock
    if ($LASTEXITCODE -ne 0) { throw "Binary SDK provisioning failed: $LASTEXITCODE" }
    foreach ($entry in @(
        'lib/cmake/Qt6/Qt6Config.cmake', 'lib/cmake/Qt6OpenGLWidgets/Qt6OpenGLWidgetsConfig.cmake',
        'lib/cmake/Qt6Test/Qt6TestConfig.cmake',
        'lib/qt6/plugins/platforms/qwindows.dll', 'lib/qt6/plugins/platforms/qoffscreen.dll',
        'lib/cmake/vtk-9.7/vtk-config.cmake', 'include/vtk-9.7/QVTKOpenGLNativeWidget.h',
        'lib/vtkGUISupportQt-9.7.lib', 'bin/vtkGUISupportQt-9.7.dll',
        'lib/vtkIOFFMPEG-9.7.lib', 'bin/vtkIOFFMPEG-9.7.dll',
        'bin/opengl32.dll', 'bin/libgallium_wgl.dll'
    )) {
        if (!(Test-Path -LiteralPath (Join-Path $prefix "Library/$entry") -PathType Leaf)) {
            throw "Expected Windows SDK file not installed: $entry"
        }
    }
    & $mamba list --no-rc --prefix $prefix --json |
        ConvertFrom-Json | Where-Object { $_.name -in 'qt6-main','vtk-base','vtk','vtk-io-ffmpeg','mesa-llvmpipe','vc14_runtime' } |
        Select-Object name,version,build_string | Format-Table
    Add-Content -LiteralPath $env:GITHUB_ENV -Value "GE_WIN_QT_PREFIX=$prefix"
    return
}

$bin = Join-Path $env:GE_WIN_QT_PREFIX 'Library/bin'
$app = (Resolve-Path -LiteralPath 'build/windows-qt-vtk/workbench/GeWorkbench.exe').Path
$appDir = Split-Path -Parent $app
# VTK imports OPENGL32.dll by name; Qt must load the same verified WGL provider.
# Never replace Windows/system DLLs or place an alternate provider globally.
foreach ($dll in 'opengl32.dll','libgallium_wgl.dll') {
    $target = Join-Path $appDir $dll
    if (Test-Path -LiteralPath $target) { throw "Refusing to overwrite $target" }
    Copy-Item -LiteralPath (Join-Path $bin $dll) -Destination $target
}
$env:PATH = "$bin;$env:PATH"
$env:QT_QPA_PLATFORM = 'windows'
$env:QT_QPA_PLATFORM_PLUGIN_PATH = Join-Path $env:GE_WIN_QT_PREFIX 'Library/lib/qt6/plugins/platforms'
$env:QT_OPENGL = 'software'
$env:QT_OPENGL_DLL = Join-Path $appDir 'opengl32.dll'
$env:LIBGL_ALWAYS_SOFTWARE = '1'
$env:GALLIUM_DRIVER = 'llvmpipe'

function Invoke-PixelProbe {
    param([string] $Mode, [switch] $Mapped)
    $arguments = @('--verify-pixels', $Mode, '--quit-after-ms', '25000')
    if ($Mapped) { $arguments += '--map-probe-window' }
    $process = Start-Process -FilePath $app -ArgumentList $arguments -WorkingDirectory $appDir -NoNewWindow -PassThru
    if (!$process.WaitForExit(60000)) {
        $process.Kill()
        throw "$Mode probe did not exit within 60 seconds"
    }
    if ($process.ExitCode -ne 0) { throw "$Mode framebuffer probe failed: $($process.ExitCode)" }
}
Invoke-PixelProbe -Mode image
Invoke-PixelProbe -Mode surface -Mapped

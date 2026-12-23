param(
    [Parameter(Mandatory)][ValidateSet('install')][string] $Stage
)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:RUNNER_TEMP 'ge-windows-qt-vtk'

if ($Stage -eq 'install') {
    New-Item -ItemType Directory -Path $root -Force | Out-Null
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
        throw 'The Windows VTK/TIFF manifest must be an explicit lock, not a solver input'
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
        'lib/cmake/vtk-9.7/vtk-config.cmake', 'include/tiffio.h', 'include/vtk-9.7/vtkVersion.h',
        'lib/vtkCommonCore-9.7.lib', 'bin/vtkCommonCore-9.7.dll',
        'lib/vtkIOFFMPEG-9.7.lib', 'bin/vtkIOFFMPEG-9.7.dll'
    )) {
        if (!(Test-Path -LiteralPath (Join-Path $prefix "Library/$entry") -PathType Leaf)) {
            throw "Expected Windows SDK file not installed: $entry"
        }
    }
    & $mamba list --no-rc --prefix $prefix --json |
        ConvertFrom-Json | Where-Object { $_.name -in 'vtk-base','vtk','vtk-io-ffmpeg','libtiff','vc14_runtime' } |
        Select-Object name,version,build_string | Format-Table
    Add-Content -LiteralPath $env:GITHUB_ENV -Value "GE_WIN_QT_PREFIX=$prefix"
    return
}

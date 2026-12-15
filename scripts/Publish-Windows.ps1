param(
    [string]$FfmpegArchive = '',
    [string]$ExistingFfmpegDir = '',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\publish\win-x64'),
    [switch]$CleanExistingOutput
)

$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$buildDir = Join-Path $repo 'build-release'
$destination = [IO.Path]::GetFullPath($OutputDirectory)

# Locate MSVC vcvars64.bat via vswhere
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vcvars = ''
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -products * -latest -property installationPath
    if ($vsPath) {
        $candidate = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path $candidate) { $vcvars = $candidate }
    }
}
if (-not $vcvars) { throw 'Visual Studio Build Tools (vcvars64.bat) not found.' }

$cmd = "`"$vcvars`" && cmake -S `"$repo`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build `"$buildDir`" --target BiliDesktop BiliDesktopTests && ctest --test-dir `"$buildDir`" --output-on-failure"
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw 'Native C++ build or tests failed.' }

if (Test-Path -LiteralPath $destination) {
    if (-not $CleanExistingOutput) { throw 'Output directory already exists. Pass -CleanExistingOutput or choose a new output directory.' }
} else {
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
}

Copy-Item -Force (Join-Path $buildDir 'BiliDesktop.exe') (Join-Path $destination 'BiliDesktop.exe')
Copy-Item -Force (Join-Path $repo 'README.md') (Join-Path $destination 'README.md')
Copy-Item -Force (Join-Path $repo 'LICENSE') (Join-Path $destination 'LICENSE')

$ariaDst = Join-Path $destination 'vendor\aria2'
New-Item -ItemType Directory -Path $ariaDst -Force | Out-Null
Copy-Item -Force (Join-Path $repo 'vendor\aria2\*') $ariaDst

$licDst = Join-Path $destination 'vendor\licenses'
if (Test-Path $licDst) { Remove-Item -Recurse -Force $licDst }
New-Item -ItemType Directory -Path $licDst -Force | Out-Null
Copy-Item -Force (Join-Path $repo 'vendor\licenses\*') $licDst

$toolDirectory = Join-Path $destination 'vendor\ffmpeg'
if ($FfmpegArchive) {
    $archivePath = (Resolve-Path -LiteralPath $FfmpegArchive).Path
    $expectedHash = '60F467265B1E312373DBCD92200C2618A74850F98D3D078E94296BB3FA2047BA'
    if ((Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash -ne $expectedHash) { throw 'FFmpeg package SHA-256 verification failed.' }
    New-Item -ItemType Directory -Path $toolDirectory -Force | Out-Null
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        foreach ($spec in @(@('/bin/ffmpeg.exe', 'ffmpeg.exe'), @('/bin/ffprobe.exe', 'ffprobe.exe'), @('/LICENSE', 'LICENSE'))) {
            $matches = @($archive.Entries | Where-Object { $_.FullName.EndsWith($spec[0], [StringComparison]::Ordinal) -and ($_.FullName.ToCharArray() | Where-Object { $_ -eq '/' }).Count -eq $(if ($spec[1] -eq 'LICENSE') { 1 } else { 2 }) })
            if ($matches.Count -ne 1 -or $matches[0].Length -le 0 -or $matches[0].Length -gt 200MB) { throw "Invalid FFmpeg archive entry: $($spec[1])" }
            $inputStream = $matches[0].Open()
            $outputStream = [IO.File]::Open((Join-Path $toolDirectory $spec[1]), [IO.FileMode]::Create)
            try { $inputStream.CopyTo($outputStream) } finally { $outputStream.Dispose(); $inputStream.Dispose() }
        }
    } finally { $archive.Dispose() }
} elseif ($ExistingFfmpegDir -and (Test-Path $ExistingFfmpegDir)) {
    New-Item -ItemType Directory -Path $toolDirectory -Force | Out-Null
    Copy-Item -Force (Join-Path $ExistingFfmpegDir '*') $toolDirectory
}

Write-Output "Native Windows Common Controls v6 release ready: $destination"

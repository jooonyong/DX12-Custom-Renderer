# Run from the renderer repository root. Downloads only model data.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if (!(Test-Path 'DX12CustomRenderer/GLTFLoader.cpp')) { throw 'Run in the solution root.' }
$dest = Join-Path (Get-Location).Path 'DX12CustomRenderer/Assets/Sponza'
[void][System.IO.Directory]::CreateDirectory($dest)
$base = 'https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/6927e3f720516e33929f0361d564a2c075f4b3d2/Models/Sponza/glTF'
function Receive-SponzaAsset([string]$leaf) {
    if ($leaf -notmatch '^[A-Za-z0-9_-]+\.(gltf|bin|jpg|png)$') { throw "Unexpected file name $leaf" }
    $path = Join-Path $dest $leaf
    if (Test-Path -LiteralPath $path) { return }
    Write-Host "Downloading $leaf"
    $tmp = "$path.$([guid]::NewGuid()).part"
    try {
        Invoke-WebRequest -Uri "$base/$leaf" -OutFile $tmp -UseBasicParsing
        if ((Get-Item $tmp).Length -eq 0) { throw "Empty $leaf" }
        if ($leaf -eq 'Sponza.bin' -and (Get-Item $tmp).Length -ne 9528220) { throw 'Incorrect buffer size' }
        [IO.File]::Move($tmp,$path)
    } finally {
        if (Test-Path $tmp) { Remove-Item -LiteralPath $tmp }
    }
}
Receive-SponzaAsset 'Sponza.gltf'
$model = Get-Content -Raw -LiteralPath (Join-Path $dest 'Sponza.gltf') | ConvertFrom-Json
if ($model.meshes[0].primitives.Count -ne 103 -or $model.images.Count -ne 69 -or $model.buffers[0].uri -ne 'Sponza.bin') { throw 'Unexpected Sponza version. Check existing files.' }
Receive-SponzaAsset 'Sponza.bin'
if ((Get-Item (Join-Path $dest 'Sponza.bin')).Length -ne 9528220) { throw 'Check existing Sponza.bin' }
foreach ($image in $model.images) { Receive-SponzaAsset $image.uri }
Write-Host "Done. Model, buffer and 69 image paths in $dest"

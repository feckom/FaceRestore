# Downloads pinned dependencies and models. Existing files are kept.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot

function Save-Url($url, $dest) {
    if (Test-Path $dest) { return }
    New-Item -ItemType Directory -Force (Split-Path -Parent $dest) | Out-Null
    Write-Host "Downloading $url"
    & curl.exe -L --fail --retry 3 -s -S -o "$dest.part" $url
    if ($LASTEXITCODE -ne 0) { throw "Download failed: $url" }
    Move-Item "$dest.part" $dest
}

function Get-Package($id, $version) {
    $dir = Join-Path $root "deps\$id"
    if (Test-Path "$dir\.ok") { return }
    $zip = Join-Path $root "deps\$id.$version.zip"
    Save-Url "https://api.nuget.org/v3-flatcontainer/$($id.ToLower())/$version/$($id.ToLower()).$version.nupkg" $zip
    Expand-Archive $zip $dir -Force
    New-Item -ItemType File "$dir\.ok" | Out-Null
    Remove-Item $zip
}

Get-Package 'Microsoft.ML.OnnxRuntime.DirectML' '1.20.1'
Get-Package 'Microsoft.AI.DirectML' '1.15.4'

$ff = 'https://github.com/facefusion/facefusion-assets/releases/download/models-3.0.0'
Save-Url 'https://github.com/opencv/opencv_zoo/raw/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx?download=' "$root\models\yunet.onnx"
Save-Url "$ff/gfpgan_1.4.onnx" "$root\models\gfpgan_1.4.onnx"
Save-Url "$ff/real_esrgan_x4.onnx" "$root\models\real_esrgan_x4.onnx"
# Demo portrait: NASA photo (public domain), as shipped with scikit-image.
Save-Url 'https://raw.githubusercontent.com/scikit-image/scikit-image/v0.24.0/skimage/data/astronaut.png' "$root\assets\demo.png"
Write-Host 'Dependencies ready.'

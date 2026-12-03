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
function Test-Hash($file, $hash) {
    if ((Get-FileHash "$root\$file").Hash -ne $hash) {
        throw "Checksum mismatch: $file (delete it and run build.bat again)"
    }
}
Test-Hash 'models\yunet.onnx' '8F2383E4DD3CFBB4553EA8718107FC0423210DC964F9F4280604804ED2552FA4'
Test-Hash 'models\gfpgan_1.4.onnx' 'ACCC4757B26BDB89B32B4D3500D4F79C9DFF97C1DD7C7104BF9DCB95E3311385'
Test-Hash 'models\real_esrgan_x4.onnx' 'AFA7FA42EED0315A3D7B2A54E79E4E44A672D3C0889C2828C4F84C9AB91EDB0B'
Test-Hash 'assets\demo.png' '88431CD9653CCD539741B555FB0A46B61558B301D4110412B5BC28B5E3EA6CB5'
Write-Host 'Dependencies ready.'

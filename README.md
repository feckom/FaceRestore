# FaceRestore

Native Win32 (C++17) app that restores faces in low-quality photos. Everything runs locally;
the network is used only by `build.bat` to download dependencies and models.

![FaceRestore: before/after comparison of the demo photo with the detected face](docs/screenshot.png)

## Use
- `build.bat` – downloads dependencies/models (about 450 MB) and builds `build\Release\FaceRestore.exe`
- `run.bat` – builds if needed and starts the app

Requirements: Windows 10/11 x64, Visual Studio 2022 Build Tools (C++ workload + Windows SDK).
A DirectX 12 GPU is recommended.

Open a photo (button, Ctrl+O, drag-and-drop), paste it (Ctrl+V) or press **Demo**.
Detected faces and landmarks are marked. **Enhance** (F5) runs the restoration; Esc cancels.
Drag the divider to compare, click a face and set its strength, then save PNG or JPG.

Command line: `FaceRestore.exe --input in.jpg --output out.png [--cpu] [--log log.txt]`

## Pipeline
1. **YuNet** (OpenCV Zoo, MIT): faces and five landmarks.
2. **Real-ESRGAN x4plus** (BSD-3-Clause): 4x upscale, tiled, on the GPU through DirectML.
   Without a usable GPU the app uses a Lanczos resample and says so.
3. **GFPGAN v1.4** (TencentARC, Apache-2.0): each face aligned to the 512x512 FFHQ template.
4. Soft-mask blend back into the upscaled photo, per-face strength.

Inputs above about 4 MP are reduced before processing (the output is 4x the processed size).

The GFPGAN and Real-ESRGAN ONNX files are third-party conversions from
`facefusion/facefusion-assets`; `scripts/fetch.ps1` verifies their SHA-256. Check the upstream
model licences before redistributing.

# Session notes

## Decisions
- Native Win32 C++ + ONNX Runtime 1.20.1 DirectML (replaces the browser/WebGPU wording of the spec).
- UI language: English, as in the spec.
- Work autonomously; stop only for critical decisions or errors. Commit after each finished step.

## State (2026-12-03)
- All features implemented. Verified: build, CLI on GPU and `--cpu`, two-face 4.5 MP photo, GUI with `--demo --enhance`, Cancel.
- Not verified by hand: drag-and-drop, clipboard paste, strength slider interaction, save dialogs.

## Pitfalls
- `small` is a macro in Windows headers.
- The shell does not search the current directory: use `cmd /c .\build.bat`.

## Ideas
- Installer/portable zip, batch processing, zoom and pan.

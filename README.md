# ClaneDrumk1 — Windows VST3 build

This is the source project for the ClaneDrumk1 VST3 plugin (JUCE 8.0.4).

## Build the Windows 11 VST3 with GitHub Actions

1. Create a new repository on GitHub.
2. Upload the contents of this folder to the repository root (keep `.github/workflows/build.yml`).
3. Open the repository's **Actions** tab and select **Build ClaneDrumk1 VST3**.
4. Run **Run workflow** (or push a commit to trigger it).
5. When the run finishes successfully, open the run and download the artifact named **ClaneDrumk1-VST3-windows**.
6. Extract the downloaded artifact. Copy `ClaneDrumk1.vst3` to:
   `C:\Program Files\Common Files\VST3`

Restart your DAW and rescan its VST3 plugins.

## Local build (Windows with Visual Studio 2022)

Install Visual Studio 2022 with the **Desktop development with C++** workload and CMake.
Then run from this folder in PowerShell:

```powershell
cmake -S . -B build -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target ClaneDrumk1_VST3
```

The expected output is:
`build\ClaneDrumk1_artefacts\Release\VST3\ClaneDrumk1.vst3`

JUCE 8.0.4 is fetched by CMake during configuration, so an internet connection is required for the first build.

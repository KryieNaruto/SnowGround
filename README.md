# SnowGround

CMake + OpenSceneGraph (OSG) project for an interactive snow-ground effect.
Built with Visual Studio 2026. Rendering uses OSG only (no hand-written OpenGL).

## Layout

```text
雪地/
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/FetchOSG.cmake   # FetchContent: OpenSceneGraph-3.6.5
├── src/main.cpp           # Viewer, terrain, sphere drag, CSG imprint, GPU deform
├── shaders/               # snow tessellation + PBR, deform pass
├── assets/textures/       # Snow004 albedo / roughness / normal
├── plan/                  # Phase plans (Chinese)
├── out/captures/          # Acceptance screenshots
└── docs/
```

## Requirements

- CMake 3.24+
- Visual Studio 2026 (generator: `Visual Studio 18 2026`)
- Git (needed by FetchContent to clone OSG)
- Network access on first configure (downloads OSG)

## Configure / Build

```powershell
cmake --preset x64-Debug
cmake --build out/build/x64-Debug --config Debug --target SnowGround
```

Run:

```powershell
.\out\build\x64-Debug\Debug\SnowGround.exe
.\out\build\x64-Debug\Debug\SnowGround.exe --capture out\captures\shot.png
.\out\build\x64-Debug\Debug\SnowGround.exe --capture-close
```

- Drag the sphere on the snow to carve bowl-shaped tracks with volume-conserving rims.
- **F2** captures the framebuffer.

## Current status

| Phase | Status |
|-------|--------|
| Scaffold + Blinn-Phong + PBR + textures | Done |
| Drag + tessellated height field | Done |
| Collision + imprint + volume rim + GPU deform | Done |
| Sphere / swept-sphere CSG imprint (no cylinder stamp) | Done (`out/captures/step6_sphere_csg.png`) |
| Lighting polish (hemisphere ambient, contact AO) | Done (`out/captures/step7_lighting.png`) |
| Material optics vs reference (SSS / sparkle / grain) | First pass done (`plan/11`); revise A→B→C in `plan/12-光学逼近修订三步.md` |

Plans live under [`plan/`](plan/README.md).

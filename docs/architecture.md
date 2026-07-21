# Architecture (placeholder)

High-level module split for upcoming snow-ground work. Nothing is implemented yet.

## Planned modules

| Area | Location | Role |
|------|----------|------|
| Application entry | `src/` | OSG `Viewer`, scene setup, main loop |
| Snow shaders | `shaders/` | Ground cover, accumulation, disturbance |
| Textures / models | `assets/` | Snow albedo/normal maps, terrain meshes |
| Third-party | FetchContent OSG | Scene graph and rendering via OpenSceneGraph |

## Dependency

- **OpenSceneGraph** — fetched by [`cmake/FetchOSG.cmake`](../cmake/FetchOSG.cmake), pinned to tag `OpenSceneGraph-3.6.5`.

## Next steps

1. Minimal OSG Viewer executable under `src/`
2. Terrain / ground mesh and snow material
3. Accumulation, disturbance, particles

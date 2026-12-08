# fsysview

A model viewer and editor for the `.fsys` archives of **Pokémon Colosseum**, **Pokémon XD: Gale of Darkness** and **Pokémon Battle Revolution**, written in C++17 (OpenGL 3.3 + Dear ImGui).

It opens an archive, decompresses it, parses every model entry, and shows it with its skeleton, skinning, materials, textures and animations. Edits are written straight back into the game data, and **Save** rebuilds and re-compresses the archive.

| Game | Archive | Model container | Scene format |
|---|---|---|---|
| Colosseum | FSYS v1.02 | PKX (DAT at 0x40) | HAL sysdolphin (HSD) `.dat` |
| XD | FSYS v2.01 | PKX (0xE60 header) | HAL sysdolphin (HSD) `.dat` |
| Battle Revolution | FSYS v2.51 | — (normal + shiny entries) | Genius Sonority SDR model |

Loose `.pkx`, `.dat` and `.sdr` files can also be opened directly.

## Features

**Archives**
- LZSS decompression and a matching compressor. Saved archives have the original layout (header, entry table, names, 0x20 alignment, footer). Recompressed sizes come out within 0.3 % of the originals.
- `repack` command for round-trip testing. All eight sample archives come back with byte-identical entry contents.
- Export and replace any decompressed entry.

**Models**
- HSD: the JOBJ tree (bones and inverse bind matrices); DOBJ, MOBJ, TOBJ and POBJ; GX display lists (quads, triangles, strips, fans; direct, index8 and index16 attributes; every component type; NBT normals; vertex colours; up to 4 UV sets).
- HSD skinning: envelope (multi-weight) skinning, single-bind joints, and rigid POBJs.
- HSD morphs: shape sets, played by shape animations, with a manual blend slider.
- SDR: multiple skeletons, joint / null / mesh nodes, Maya joint-orient and pivot transforms, 1-bone, 2-bone and override weight tables, and mesh parts with their own materials.

**Shaders (decompiled)**

GameCube/Wii GPUs have no programmable pixel shaders. A material's "shader" is a program for the TEV (texture environment) unit, which the game engine builds at runtime from the material data. fsysview rebuilds that program for every material, prints it as a GX TEV stage listing, compiles it to GLSL, and renders the material with it.

- **Colosseum / XD:** a port of sysdolphin's material compiler.
  - `MObjMakeTExp`, `TObjMakeTExp` and `MakeColorGenTExp` come from `mobj.c`/`tobj.c` as decompiled by the [doldecomp/melee](https://github.com/doldecomp/melee) project. The library is the same HAL sysdolphin.
  - The resulting expression graph is the one the game builds:
    - base colour from the material or the vertices
    - per-texture colormap/alphamap stages, routed by lightmap (diffuse+ambient, specular, ext)
    - TOBJ TEV stages using the konst/reg0/reg1 registers
    - `× COLOR0` diffuse lighting (or the toon ramp)
    - `specular × COLOR1` added on
  - Texture coordinate generation is ported from `TObjSetupMtx`: UV matrices (`S·R·T`), reflection sphere maps and highlight maps.
  - Pixel-engine state is ported from `HSD_SetupPEMode`: blend, depth and alpha-test defaults for XLU / no-z-update materials, or the material's own PE block.
- **Battle Revolution:** the program is rebuilt from the SDR material's shading blocks, decoded from the data in all sample files:
  - base texture × diffuse, × COLOR0 lighting
  - specular layer: colour × mask × sphere env map (slots with texgen source NRM), or a Phong highlight
  - emission layer: colour × mask × map (Dialga's glowing lines, Giratina's red spots)
  - flag bits 1/2 mark the emission and env layers; this held for every material checked.
- **In the editor:** Inspector → material → *Shader (decompiled)* shows the TEV stage listing and the generated GLSL. Both update live as you edit material values.
- **From the command line:** `fsysview shaders <file> <dir>` writes `.tev.txt` and `.frag.glsl` for every material.
- **Debug views:** normals, UV0, vertex colour, per-bone weight heat-map, first TEV stage only. You can also toggle textures, lighting, wireframe, skeleton, grid, bounding box and culling.

**Textures**
- Decodes every GX format: I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, C4, C8, C14X2 (with IA8 / RGB565 / RGB5A3 palettes) and CMPR.
- Replace a texture from PNG/TGA/BMP/JPG. The image is re-encoded in the texture's own format, resized to fit if needed, and its mip chain is rebuilt.
  - CMPR uses a block encoder.
  - Paletted textures get a new median-cut palette (or keep the old one if you choose).
- Export single textures or all of them as PNG.

**Animations**
- HSD joint animations (FOBJ packed keys, exact port of the game's Hermite / linear / constant evaluation).
- HSD material colour animations and texture animations (image swaps such as blinking eyes, plus UV scrolling and scaling).
- SDR actions: per-bone curves, quantised values, Hermite tangents, sampled tracks.
- Timeline with play, pause, step, loop and speed controls.
- Curve viewer: plot plus key table. **Key values can be edited**; they are re-encoded in the key's original precision.

**Editing** (all in place, with undo/redo)
- Bone rest transforms (translation, rotation in degrees, scale) and flags
- Material colours, alpha, shininess, render flags
- PE blend, alpha-test and depth settings
- TOBJ coordinates, scale/rotation/translation, wrap, repeat, blend factor, flags, and TEV registers/args
- Animation key values and end frames
- PKX header fields, the XD shiny colour filter, and animation metadata
- Textures, and whole entries

**Export**
- glTF 2.0 binary (`.glb`): skeleton, skin weights, materials, embedded textures and every skeletal animation. All eight sample models pass the Khronos glTF validator with 0 errors and 0 warnings.
- Wavefront OBJ + MTL + PNG, either at the rest pose or at any animation frame.
- Headless PNG rendering from the command line.

## Building

Requirements: CMake ≥ 3.16, a C++17 compiler, OpenGL 3.3. GLFW is used from the system if found; otherwise it is downloaded automatically (needs `git`). Dear ImGui, glad and stb are bundled in `third_party/`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

- **Windows (Visual Studio 2019+):** open the folder in VS ("Open Folder") or run the two commands above from a Developer prompt.
- **Linux:** `sudo apt install build-essential cmake libglfw3-dev libgl-dev`, then build as above.
- **macOS:** `brew install cmake glfw`, then build as above.
- **Headless / CLI only:** add `-DFSYSVIEW_GUI=OFF`. This needs no OpenGL and drops the `render` command.

## Usage

```
fsysview                       open the editor
fsysview pkx_lugia.fsys        open the editor with a file (or drag files onto the window)

fsysview info <file> [-v]                      summary; -v lists textures, materials, meshes, animations, bones
fsysview extract <file> <dir>                  write decompressed entries (.pkx / .sdr / .bin)
fsysview textures <file> <dir>                 every texture as PNG
fsysview export <file> out.glb                 glTF with skeleton, skin, materials, animations
fsysview export <file> out.obj [--anim N --frame F]
fsysview replace-texture <file> <entry> <tex#> new.png out.fsys [--keep-palette]
fsysview replace-entry <file> <entry> raw.bin out.fsys
fsysview shaders <file> <dir>                 decompiled TEV listing + GLSL per material
fsysview repack <file> out.fsys                rebuild + verify
fsysview render <file> out.png [--entry N] [--anim N] [--frame F] [--size W H]
                                [--yaw D] [--pitch D] [--shiny] [--skeleton] [--wire]
```

### Editor controls

| Input | Action |
|---|---|
| Left drag / right or middle drag / wheel | orbit / pan / zoom |
| F | frame model |
| Space, ← → | play/pause, step frame |
| T L W K G H | textures, lighting, wireframe, skeleton, grid, shiny preview |
| Ctrl+O / Ctrl+S / Ctrl+Z / Ctrl+Y | open / save / undo / redo |

How the editor is laid out:
- **Scene panel (left):** archive entries (for PBR: normal and shiny), container data, the bone hierarchy, meshes with visibility toggles, materials, textures and animations.
- **Inspector (right):** edits whatever is selected. Every field writes into the file; hover a field for notes on its bits and values.
- **Unsaved changes:** shown in the menu bar and with `*` on the entry.

## How editing works

Every editable value remembers its byte offset inside the decompressed entry. An edit patches those bytes and re-parses the model. Structure sizes therefore never change, and the saved archive is always valid game data. This also means:

- A replacement texture keeps the original's size and format (it is resized and re-encoded to fit).
- Key edits change values, not the number or timing of keys.
- Geometry is view-only: meshes can be hidden in the viewer, but importing new geometry is not supported.

## Known limits

- **PBR texture-swap actions** (e.g. `tx_wink`) are listed but not played.
- **PKX animation metadata** and the Colosseum trailer words are shown as labelled raw fields. Their exact meaning isn't fully documented.
- **XD shiny preview** (channel swizzle + colour) is an approximation of the in-game filter. PBR shiny models are separate entries, so they are exact.
- **Lighting:** one directional light plus ambient, not the game's per-scene lights. The TEV math runs in float rather than the hardware's 8/10-bit fixed point.
- **PBR shaders:** reconstructed from material data. The Battle Revolution executable was not available, so the colour at `+0x70`, the float at `+0x68` and some flag bits are interpreted, not decompiled.
- **RENDER_TOON:** uses a global toon texture owned by the game scene, not the model. None of the samples use it.
- **HSD shape-set morphs and the full TEV path** are implemented but none of the sample files use them, so they have not been checked against real data.

## Layout

```
src/util      binary I/O, LZSS, math, PNG I/O
src/formats   fsys, gxtexture, hsd (Colosseum/XD), pkx, sdr (PBR)
src/scene     unified model, pose evaluation, skinning, Document (editing),
              tev.cpp = shader decompiler (TEV programs -> listing / GLSL)
src/render    OpenGL renderer + GX-style shader
src/export    glTF / OBJ / PNG exporters, text dumps
src/app       CLI, ImGui editor, offscreen renderer
```

## Credits

Format knowledge cross-checked against:
- [doldecomp/melee](https://github.com/doldecomp/melee) (sysdolphin material/TEV compiler, texgen, PE setup)
- [HSDLib](https://github.com/Ploaj/HSDLib) (HSD structures, FOBJ decoding)
- [GoD-Tool](https://github.com/PekanMmd/Pokemon-XD-Code) (PKX layout)
- [pbr-models-import-export](https://github.com/bgsamm/pbr-models-import-export) (SDR layout)

All three were checked against the actual game files.

Third-party code: Dear ImGui (MIT), GLFW (zlib), glad (MIT/Apache-2.0), stb (public domain / MIT).

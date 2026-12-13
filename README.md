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
- Envelope meshes whose owner joint is not a skeleton root follow sysdolphin's `_HSD_mkEnvelopeModelNodeMtx`: they are first moved by inverse(skeleton root) × owner, evaluated each frame. Lugia's and Groudon's envelope matrices are relative to their skeleton root (Lugia's hip joint with its 1.5× scale), so without this rule their meshes came out about 2× too large and their wings bent wrongly. The T-pose places Colosseum/XD bound joints through the same skeleton frame.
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
- SDR actions: per-bone curves, quantised values, Hermite tangents, sampled tracks (held per frame, as in the game).
- SDR action length comes from the action header (end time at +0x0C, seconds × 60). The curves are cut from one long timeline shared by all actions and still carry the neighbouring clips' keys, so the last key is not the clip's end. With the header lengths, every looping clip (`wait`, `run`, ...) returns exactly to its first pose. For example, Giratina's `wait` is 120 frames and Dialga's is 180.
- SDR material curves: eye blinks (UV steps through an eye atlas in `tx_wink` / `tx_sleep` / `tx_wakeup`, also in idle animations) and glow pulses (emission colour, e.g. Dialga's lines and Giratina's red spots). The viewer plays both.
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
- **Super Smash Bros. Brawl BRRES** (see below): MDL0 version 9, TEX0/PLT0, CHR0 v4, SRT0 v4, PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3.

## T-pose

Every model can be shown and exported in its **T-pose**: the bind pose the artists modelled and skinned the meshes in. In the T-pose, Lugia and Ho-Oh spread their wings, Rayquaza lies straight, and the Battle Revolution models stand in their modelling pose. This differs from the rest pose, which is the default pose the game stores for each bone.

- **Editor:** choose `(T-pose)` in the animation list, use `View > T-pose`, or press **P**. The camera reframes to the pose. While the T-pose is shown, glTF, OBJ and Brawl exports from the File menu use it.
- **CLI:** add `--tpose` to `export`, `render` or `brawl`.

How it is built: bones that have an inverse bind matrix are placed exactly at that matrix's inverse. Every other bone (effect points, controllers, helpers) keeps its rest offset from its parent. Skinned vertices therefore land on their original modelled positions.

Checked against the Dialga, Palkia and Giratina COLLADA reference models (IONET exports of the Battle Revolution models):

| Model | Vertices vs. reference (max distance) | Bones matching the reference skeleton |
|---|---|---|
| Dialga | 0.008 (model is 79 units tall) | 108 / 109 |
| Palkia | 0.016 (68 units) | 102 / 105 |
| Giratina | 0.013 (57 units) | 109 / 110 |

The rest pose is off by up to 20 units on the same models. Five bones differ from the reference skeletons, only in position: `dialga_cont`, `cont_hip`, `cont_spine`, `cont_neck1` and Giratina's `center`. They are controller bones with Maya rotate pivots, and no vertices are weighted to them. fsysview places them with the pivots, which matches how they animate in the game. The reference exporter appears to ignore the pivots.

## Brawl export (MDL0 v9 + CHR0 / SRT0 / PAT0 / CLR0 / VIS0 / SHP0)

`File > Export Brawl BRRES...` in the editor, or `fsysview brawl <file> out.brres`, writes one `.brres` that BrawlCrate and the game's NW4R runtime can load:

| Section | Contents |
|---|---|
| **Names** | Objects are `polygon0`, `polygon1`, ... in mesh order. Position, normal and colour arrays are named after the source mesh (e.g. `dialga_body_2800_part_0`), UV sets are `#0`, `#1`, ..., and shape targets are `<array>_shape<k>`. |
| **MDL0 v9** | Bone tree with SRT, bind and inverse-bind matrices. The real inverse bind matrices are kept, so PBR models whose bind pose differs from their rest pose skin correctly. NodeTree / NodeMix / DrawOpa / DrawXlu definitions; one envelope node per unique weight set. One object per mesh, with position, normal, colour and UV arrays. Objects are single-bound when every vertex uses one bone; otherwise they are weighted, split into groups of up to 10 matrices with the position/normal matrix loads. |
| **Materials** | Cull mode, translucent (XLU) flag, alpha test, depth and blend from the HSD PE state, light channels (lit, vertex colour or flat) and texture references (wrap and filters). Texgens are UV or reflection (EnvCamera). HSD UV scale/rotation/translation is baked into the UV arrays. |
| **Shaders** | The decompiled TEV program of every material (see *Shaders*) is compiled to real GX TEV stages. Intermediate results get PREV/C0–C2 by register allocation, constants are packed into konst colours K0–K3 (whole registers for colours, single channels for scalars) or preloaded C registers, and texture and colour-channel orders are set. Up to 16 stages; the samples use 3–10. |
| **TEX0 / PLT0** | Original GX texture data with all mip levels, copied bit for bit, and palettes for C4/C8/C14X2. Identical images are written once: same format, size, pixel data (every mip level) and palette. Materials and PAT0 keys that used a copy point at that single texture. The samples go from 44 to 19 textures (Groudon), 56 to 18 (Rayquaza), 15 to 8 (Dialga). |
| **CHR0 v4** | Every skeletal animation, sampled per frame from the same evaluator the viewer uses, converted to scale / XYZ Euler degrees / translation, then reduced to Hermite (I12) keys within a tight tolerance. Constant channels become fixed values. |
| **SRT0 v4** | Texture scale / rotation / translation per material and texture reference: HSD UV scrolls (all five Colosseum/XD samples) and the PBR eye-atlas blinks. The game's UV transform is evaluated per frame, made relative to the transform baked into the UV arrays, and converted to NW4R's Maya texture-matrix parameters. Constant components become fixed values, the rest I12 keys. |
| **PAT0 v3** | Texture-swap tracks (HSD image swaps), with palettes when the frames are paletted. |
| **CLR0 v3** | Material colour animation, written to the registers the compiled shader actually reads. The animated material state is evaluated per frame, run through the material's constants and packed like the static shader: konst colours K0–K3, colour registers C0–C2, and light-channel ambient. Only the changing channels are animated; the rest are masked to keep the material's value. Dialga's and Giratina's glow pulses export this way; HSD material colour tracks use the same path. |
| **VIS0 v3** | Bone visibility: a visibility bone (the bone an object is drawn with) is switched off on frames where the animation collapses it to zero scale. |
| **SHP0 v3** | Morph (shape) animation. Each morph target is written as an extra vertex and normal array, converted exactly like the base mesh; the blend value becomes per-target weights. |

CLI options: `--entry N`, `--name NAME` (model name), `--bone-prefix TEXT`, `--material-prefix TEXT`, `--tristrip`, `--tpose`, `--no-anims` (MDL0 + textures only), `--no-chr0`, `--no-srt0`, `--no-pat0`, `--no-clr0`, `--no-vis0`, `--no-shp0`, or `--only chr0,srt0,...`. In the editor, `File > Brawl export contents` has the same switches and the two prefix fields.

**Triangle strips (`--tristrip`, or `Triangle strips (tristripper)` in the editor):** objects are drawn with GX triangle strips instead of plain triangle lists. First, vertices that are identical in every attribute (position, normal, colour, UVs, morph targets, bone) are merged, so strips can run across mesh seams. Then a greedy stripper builds strips inside each matrix group, keeping every triangle's facing (GX strips alternate winding). Leftover single triangles stay in a list. Same triangles and facing as the list export, checked on every object of all 8 models (`brres_check.py --same-tris list.brres`). Vertex indices sent drop by 40–60% (Lugia 2712 → 1110, Dialga 8394 → 4836), display lists by 30–55%, and files by 3–12%.

**Name prefixes:** `--bone-prefix` is prepended to every bone name, in the MDL0 and in the CHR0 and VIS0 entries. `--material-prefix` is prepended to every material name and its shader, in the MDL0 and in the SRT0, PAT0 and CLR0 entries. Names are made safe and unique after the prefix is added. Objects, arrays and textures keep their names.

Which files the samples produce: CHR0 for every animation; SRT0 for every animation with a UV scroll or eye blink (5–11 per model); CLR0 for Dialga (11) and Giratina (13). None of the samples have texture swaps, visibility changes or morph targets, so PAT0, VIS0 and SHP0 were checked with a synthetic test (Kyogre with an added image swap, a bone collapsed to zero scale, and three morph targets).

**`--tpose` (recommended for editing in BrawlCrate):** the MDL0 bones' SRT values are the T-pose, so every bone's SRT, bind matrix and inverse bind matrix agree. Without it, the bones' SRT values hold the rest pose while the bind matrices hold the T-pose. BrawlCrate rebuilds the bind matrices from SRT when a bone is edited, which would then distort the mesh. With `--tpose`, every CHR0 animation keys every bone, so bones that an animation doesn't move still return to their rest pose.

**How it was validated.** Neither BrawlBox nor the game could be run here, so `tools/` holds two independent Python checkers written from the format documentation:
- `brres_check.py` parses the whole BRRES and checks sizes, offsets and string tables. It runs the NW4R patricia-tree lookup on every resource group, decodes every object's display list and matrix loads, and checks bone matrices. It then skins the decoded geometry with the decoded CHR0 keys and compares it to the viewer's own OBJ export. All 8 sample models match at rest and at 6 animation frames each, within 0.07% of the model's size.
- `gltf_pose_check.py` skins an exported `.glb` at an animation frame and compares it with the OBJ export. Max deviation is 0.0001 units in both rest and T-pose mode. The glTF meshes are now always bound in the T-pose (the inverse bind matrices are the game's own).
- `tev_sim.py` decodes the material and shader registers and runs a GX TEV simulator on random inputs. It compares the result with the decompiled program (`fsysview brawl ... --tev-test vectors.json`). All 121 shaders match exactly.
- `tev_sim.py file.brres x --anim vectors.json.anim.json` checks the animation files end to end. It rebuilds NW4R's Maya texture matrix from the decoded SRT0 keys and compares it with the game's animated UV transform: max error 5e-8 on all 8 models. It also applies the decoded CLR0 colours to the decoded TEV registers, runs the shader simulator, and compares with the decompiled program under the animated material state: max 0.3/255. With CLR0 ignored, the same check fails by up to 253/255.
- The Dialga eye SRT0 reproduces the raw game curve frame for frame (`tx_wink`: V = 0, 0, 0.125, 0.125, 0.25, 0.25, 0.125, 0.125, 0).
- The synthetic test checks PAT0 keys; VIS0 bits (off for exactly the collapsed frames); and SHP0, by blending the decoded shape arrays with the decoded weights and skinning with CHR0. That matches the viewer to 0.02% of the model's size; without SHP0 it is off by 3%.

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
fsysview export <file> out.glb [--tpose]       glTF with skeleton, skin, materials, animations
fsysview export <file> out.obj [--anim N --frame F] [--tpose]
fsysview replace-texture <file> <entry> <tex#> new.png out.fsys [--keep-palette]
fsysview replace-entry <file> <entry> raw.bin out.fsys
fsysview shaders <file> <dir>                 decompiled TEV listing + GLSL per material
fsysview repack <file> out.fsys                rebuild + verify
fsysview brawl <file> out.brres [--entry N] [--name NAME] [--no-anims] [--tpose]
                                               Brawl BRRES: MDL0 v9 + shaders, TEX0/PLT0, CHR0 v4, SRT0 v4,
                                               PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3
                                               [--no-chr0 --no-srt0 --no-pat0 --no-clr0 --no-vis0 --no-shp0 | --only LIST]
fsysview render <file> out.png [--entry N] [--anim N] [--frame F] [--size W H]
                                [--yaw D] [--pitch D] [--shiny] [--skeleton] [--wire] [--tpose]
```

### Editor controls

| Input | Action |
|---|---|
| Left drag / right or middle drag / wheel | orbit / pan / zoom |
| F | frame model |
| Space, ← → | play/pause, step frame |
| T L W K G H | textures, lighting, wireframe, skeleton, grid, shiny preview |
| P | T-pose on/off |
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

- **PBR material curves:** two kinds are decoded: texture-slot translation (`0x14`) and texture-slot colour (`0x1B`). Colour curves on the emission-map slot drive the glow. Palkia's pearl has a colour curve on its base texture slot whose effect in the game is unknown; it is loaded and visible in the curve list, but not applied and not exported.
- **PKX animation metadata** and the Colosseum trailer words are shown as labelled raw fields. Their exact meaning isn't fully documented.
- **XD shiny preview** (channel swizzle + colour) is an approximation of the in-game filter. PBR shiny models are separate entries, so they are exact.
- **Lighting:** one directional light plus ambient, not the game's per-scene lights. The TEV math runs in float rather than the hardware's 8/10-bit fixed point.
- **PBR shaders:** reconstructed from material data. The Battle Revolution executable was not available, so the colour at `+0x70`, the float at `+0x68` and some flag bits are interpreted, not decompiled.
- **RENDER_TOON:** uses a global toon texture owned by the game scene, not the model. None of the samples use it.
- **Brawl export:** scene lighting in Brawl comes from the stage's light set, so lit materials use light 0 of that set. CLR0 masks follow BrawlCrate's description (mask bits keep the material's value). The output has not been run in the game itself. PAT0, VIS0 and SHP0 have only been checked with synthetic data.
- **HSD shape-set morphs and the full TEV path** are implemented but none of the sample files use them, so they have not been checked against real data.

## Layout

```
src/util      binary I/O, LZSS, math, PNG I/O
src/formats   fsys, gxtexture, hsd (Colosseum/XD), pkx, sdr (PBR)
src/scene     unified model, pose evaluation, skinning, Document (editing),
              tev.cpp = shader decompiler (TEV programs -> listing / GLSL)
src/render    OpenGL renderer + GX-style shader
src/export    glTF / OBJ / PNG exporters, text dumps,
              brres.cpp = Brawl BRRES writer (MDL0 v9, TEX0, PLT0, CHR0, SRT0, PAT0, CLR0, VIS0, SHP0)
tools         independent BRRES checker and GX TEV simulator (Python)
src/app       CLI, ImGui editor, offscreen renderer
```

## Credits

Format knowledge cross-checked against:
- [BrawlCrate](https://github.com/soopercool101/BrawlCrate) (BRRES / MDL0 / CHR0 / SRT0 / PAT0 / CLR0 / VIS0 / SHP0 layouts, Maya texture matrix, resource-group tree)
- [doldecomp/melee](https://github.com/doldecomp/melee) (sysdolphin material/TEV compiler, texgen, PE setup)
- [HSDLib](https://github.com/Ploaj/HSDLib) (HSD structures, FOBJ decoding)
- [GoD-Tool](https://github.com/PekanMmd/Pokemon-XD-Code) (PKX layout)
- [pbr-models-import-export](https://github.com/bgsamm/pbr-models-import-export) (SDR layout)

All three were checked against the actual game files.

Third-party code: Dear ImGui (MIT), GLFW (zlib), glad (MIT/Apache-2.0), stb (public domain / MIT).

## Preview

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/5f4c0d53-65ed-4703-b266-866f82dbf18a" />

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/180a313d-aec0-4d48-b0bc-68e826ff6264" />

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/8a24c2aa-e884-4219-99e5-ac509b5bc23b" />

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/eaa38fa2-6eb3-4ff2-a41c-8b318a194ef7" />

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/4ae44bb5-463a-4db0-a4de-faf945a35659" />

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/b3cdaba1-282d-4004-a1ad-4dd466523883" />

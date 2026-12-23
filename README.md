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
- Envelope meshes whose owner joint is not a skeleton root follow sysdolphin's `_HSD_mkEnvelopeModelNodeMtx`: they are first moved by inverse(skeleton root) × owner, evaluated each frame as the local chain between them. NW4R has no per-mesh matrix, so the Brawl export bakes it; it warns if an animation moves it (none of the samples do). Lugia's and Groudon's envelope matrices are relative to their skeleton root (Lugia's hip joint with its 1.5× scale), so without this rule their meshes came out about 2× too large and their wings bent wrongly. The T-pose places Colosseum/XD bound joints through the same skeleton frame.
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
  - **Unlit materials** (shading-flags bit 0 clear) are drawn as texture × material ambient colour, with no lighting. Their alpha is the material alpha, and the material is blended when that alpha is below 1.
    - Only Cresselia's `wingMat` uses this: flags `0x1EA`, ambient white with alpha `0xE5`, and a black diffuse.
    - Earlier versions treated it as lit (texture × black diffuse), which is why the wings were pure black.
    - The wings now render pink and slightly translucent. The renderer, the decompiled listing and the Brawl export (blended material, no depth write) all follow this.
- **In the editor:** Inspector → material → *Shader (decompiled)* shows the TEV stage listing and the generated GLSL. Both update live as you edit material values.
- **From the command line:** `fsysview shaders <file> <dir>` writes `.tev.txt` and `.frag.glsl` for every material.
- **Debug views:** normals, UV0, vertex colour, per-bone weight heat-map, first TEV stage only. You can also toggle textures, lighting, wireframe, skeleton, grid, bounding box and culling.

**Translucent (XLU) materials with alpha**
- Every material inspector has a **Translucency** section that says whether the material is drawn in the opaque or the XLU (translucent) pass, and why. It also has a material-alpha slider.
- **Colosseum / XD:**
  - **XLU** checkbox: writes render-flags bit 30 (`RENDER_XLU`), or the PE blend mode when the material has a PE block.
  - **Material alpha:** the MOBJ alpha. It takes effect when the alpha source includes the material.
  - In the samples, Ho-Oh's `MOBJ_9` and Rayquaza's `MOBJ_3`, `MOBJ_20`, `MOBJ_26` and `MOBJ_27` are XLU with cut-out texture alpha.
- **Battle Revolution:** the files have no XLU flag. A material is drawn XLU when its alpha is below 255 or its base texture has transparent texels.
  - The **Alpha** value writes the alpha byte of both material colours.
  - Cut-out texture alpha (only fully clear or fully opaque texels) keeps depth writes. Smooth alpha turns them off.
  - Both use the alpha test GREATER 0, like sysdolphin's XLU default.
- **Brawl export:** XLU materials get the MDL0 XLU flag and go in the XLU draw list. Their pixel mode blends SRCALPHA / INVSRCALPHA with the same alpha test and depth rule. `tools/brres_check.py` lists the XLU materials it finds.

**Duplicate materials and textures are merged**
- Two materials that are identical in every respect are listed once (Colosseum/XD too: Rayquaza goes from 30 to 19 materials, Groudon from 24 to 18, Kyogre from 16 to 13; the made-up `MOBJ_n` names are not compared). This covers values, shading flags, texture slots and their animation curves, and is common in PBR files, where each mesh node carries its own copy (Cresselia's two `wingMat`s, Dialga's `dialga_body_hard`). Textures that point at the same pixel data are merged the same way.
- The file keeps every copy. Editing the merged entry writes the same value to all of them, for material colours, flags, slot settings and animation keys. The normal and shiny models therefore stay consistent with themselves.
- Dialga's three `dialga_body_hard` copies are one material too. Their shading-flags words differ (`0x1ED` vs `0x185`), but only in bits 3, 5 and 6, which have no known effect. The merge compares only the known bits (0 lit, 1 emission, 2 specular). Editing the flags changes those bits in every copy and leaves each copy's unknown bits as they were.
- Materials that share a name but differ in a known setting would still be kept and listed with a suffix (`_2`), so names stay unique. None of the nine samples has one.
- One byte of the PBR texture-slot block ("Tex gen byte 3": 0, 5 or 7) differs between otherwise identical copies in different mesh nodes, and nothing reads it. It is ignored when comparing.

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
- **glTF 2.0** as `.gltf` (JSON + `.bin` + PNGs, or one file with everything embedded) or **GLB** (binary, see below): skeleton, skinned meshes, morph targets, materials with embedded textures, every animation.
- Wavefront OBJ + MTL + PNG, either at the rest pose or at any animation frame.
- **Valve SMD** (see below): reference SMD with skeleton and skinned triangles, one animation SMD per animation.
- **FBX** (binary 7.4, see below): skeleton, skinned meshes, blend shapes, materials with embedded textures, every animation.
- **COLLADA** (`.dae`, see below): skeleton, skinned meshes with normals, every UV layer and vertex colours, materials and textures, animations.
- **MikuMikuDance PMX 2.0** with **MikuMikuEffect** shaders (`.fx`) and an effect map (`.emd`), see below.
- Headless PNG rendering from the command line.
- **Super Smash Bros. Brawl BRRES** (see below): MDL0 version 9, TEX0/PLT0, CHR0 v4, SRT0 v4, PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3.

## T-pose

Every model can be shown and exported in its **T-pose**: the bind pose the artists modelled and skinned the meshes in. In the T-pose, Lugia and Ho-Oh spread their wings, Rayquaza lies straight, and the Battle Revolution models stand in their modelling pose. This differs from the rest pose, which is the default pose the game stores for each bone.

- **Editor:** models open in their T-pose. Choose an animation or `(rest pose)` in the animation list, press Play, or press **P** to toggle. The camera reframes to the pose. While the T-pose is shown, glTF, OBJ and Brawl exports from the File menu use it.
- **CLI:** the T-pose is the default for `export`, `render` and `brawl`; add `--rest-pose` to use the game's rest pose instead. An explicit `--anim N --frame F` always shows that frame.

How it is built: bones that have an inverse bind matrix are placed exactly at that matrix's inverse, so skinned vertices land on their original modelled positions. Bones without one (controllers such as `center`, `dialga_cont` or `cont_hip`, effect points, helpers) have no recorded T-pose. They take their offset from a **reference skeleton** when one matches the model, otherwise they keep their rest offset from their parent.

**Built-in reference skeletons.** fsysview ships the T-pose skeletons of nine Battle Revolution models, taken from COLLADA (IONET) exports of them: Dialga, Palkia, Giratina, Cresselia, Uxie (`yuxie`), Mesprit (`emrit`), Azelf (`agnome`), Darkrai and Arceus. A model uses the one whose joint names cover at least 90% of its bones; the root bone's name breaks ties. They are generated into `src/scene/tpose_refs_data.cpp` by `tools/make_tpose_refs.py`.

- **Any other skeleton:** load a `.dae` in its T-pose with **File > T-pose reference > Load reference skeleton**, or pass `--tpose-ref model.dae` to any command. It applies to every model whose bones it matches (at least half of them).
- **Off:** **File > T-pose reference > Built-in references**, or `--no-tpose-refs` (controllers then keep their rest offsets, which follow the game's Maya pivots).
- **Check:** `fsysview tpose-check <file> <reference.dae>` lists every bone that differs by more than 0.01 (`-v`: every bone).

Checked with `tpose-check` and `tools/tpose_vs_dae.py`:

| Model | Vertices vs. reference (max distance) | Bones: worst difference, bound / controllers and other unbound |
|---|---|---|
| Cresselia | 0.0008 (22 units tall) | 0.0003 / 0.0008 |
| Dialga | 0.008 (79 units) | 0.005 / 0.006 |
| Palkia | 0.016 (68 units) | 0.015 / 0.015 |
| Giratina | 0.013 (57 units) | 0.010 / 0.006 |
| Uxie (pkx_480) | 0.0007 (4.7 units) | 0.0007 / 0.0007 |
| Mesprit (pkx_481) | 0.0018 (4.8 units) | 0.0014 / 0.0003 |
| Azelf (pkx_482) | 0.0007 (4.7 units) | 0.0007 / 0.0007 |
| Darkrai (pkx_491) | 0.0039 (23 units) | 0.0039 / 0.0040 |
| Arceus (pkx_493) | 0.0073 (23 units) | 0.0064 / 0.0066 |

The small bound-bone differences are rounding in the reference files' joint chains; fsysview's bound bones come from the game's own inverse bind matrices. Before the references, nine controllers were up to 9.3 units away from the reference skeletons; they now match. They are `dialga_cont`, `cont_hip`, `cont_spine`, `cont_neck1`, Giratina's `center`, and Arceus's four `*_leg_orient` bones. Uxie, Mesprit, Azelf, Cresselia and Darkrai already matched without a reference.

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

CLI options: `--entry N`, `--name NAME` (model name), `--bone-prefix TEXT`, `--material-prefix TEXT`, `--vertex-prefix TEXT`, `--normal-prefix TEXT`, `--color-prefix TEXT`, `--array-prefix TEXT` (all three), `--tristrip`, `--no-shaders`, `--light-scale 1|2|4`, `--all-entries`, `--entries 0,1`, `--no-extra-uvs`, `--no-uv-fold`, `--no-pack-arrays`, `--optimize-textures`, `--max-texture-size N`, `--texture-mips N`, `--texture-format F`, `--rest-pose`, `--no-anims` (MDL0 + textures only), `--no-chr0`, `--no-srt0`, `--no-pat0`, `--no-clr0`, `--no-vis0`, `--no-shp0`, or `--only chr0,srt0,...`. In the editor, `File > Brawl export contents` has the same switches and the prefix fields.

**Vertex arrays for editing in BrawlBox (`--no-pack-arrays` turns it off):** each position, normal, colour and UV array holds every value once, and each facepoint has its own index into each array, as in Nintendo's models. Earlier exports repeated values (one entry per vertex, the same index for every attribute). When BrawlBox v0.77 rebuilds an edited object it chooses 8-bit or 16-bit indices from the number of *distinct* values, so Palkia's fin and gray-plate objects (476 and 294 UVs, but 179 and 237 distinct) were saved with 8-bit UV indices that still pointed past 255: every UV index above 255 lost 256, and those triangles took the UVs of other vertices (found in the edited `StgTenganPalkia.mdl0`: 320 and 56 facepoints, all with UV index = position index - 256). With packed arrays the counts agree and the indices stay valid. Packing changes no corner: positions and every UV of every triangle corner were compared with the unpacked export (0 differences), and the arrays shrink (Palkia's body: 1744 positions to 1084, UVs to 916).

**UVs folded into 0..1 (`Fold UVs into 0-1` in `File > Brawl export contents`, on by default; `--no-uv-fold` turns it off):** Palkia's body and wing textures use mirrored wrapping and about 290 of its triangles have UVs between -1 and 0 (the mirrored half). As long as the material keeps "Mirror" this is right, but BrawlBox / BrawlCrate reset the wrap mode to Repeat or Clamp when a texture reference is replaced, a material is rebuilt or the model is exported as MDL0 and imported again, and those triangles then show the wrong part of the texture. Every triangle whose UVs lie inside one period [k, k+1] is therefore moved into [0, 1]: shifted by k, and mirrored when k is odd under Mirror wrapping, which samples exactly the same texels (checked corner by corner: 15084 Palkia corners, difference 0, none left outside 0..1). Vertices shared by triangles in different periods are split. Texture layers with SRT0 animation keep their coordinates, and so do triangles that cross a period boundary (tiled textures, e.g. Ho-Oh and Rayquaza's repeated patterns), because there the wrap mode is still needed.

**UV layers (`All UV layers` in `File > Brawl export contents`, on by default; `--no-extra-uvs` turns it off):** every object gets the UV arrays its material's texture references use (with the game's texture matrix applied, as before), followed by each of the mesh's own UV layers (UV0 to UV3) that is not already one of those arrays, unchanged. So the MDL0 has all the model's UV layers in both shader modes. With plain materials (`--no-shaders`) the UV arrays of the game's other texture layers (mask, detail, emission) are written too, right after the base texture's, so every object has the same UV arrays as with the game shaders (checked object by object on all fifteen samples) and those textures can be mapped again in BrawlCrate; reflection maps use normals, not UVs. Texture references keep their texture-coordinate numbers, and an object holds at most 8 UV arrays. On the samples the mesh layers add 11 arrays to Ho-Oh and 8 to Rayquaza.

**Several entries in one BRRES (`--all-entries`, `--entries 0,1`, or `All entries in one BRRES` in `File > Brawl export contents`):** the normal and shiny models (`entry_0`, `entry_1`; every entry for Arceus' types) go into one BRRES, one MDL0 each, named after their entries. Textures with identical data are stored once; a shiny texture whose name clashes with a different normal one is renamed (`tex_0_CMPR_1`) and that MDL0 points at the new name. Animations bind by bone and material name and the two models share both, so the first model's CHR0 / SRT0 / PAT0 / CLR0 / VIS0 / SHP0 play on both; a later model's animation is only added when its data differs. Checked on all fifteen samples (`tools/brres_check.py` checks every MDL0's texture references).

**Lighting brightness (`--light-scale 1|2|4`, or `Lighting brightness` in `File > Brawl export contents`; default x2):** Brawl's stage lights and BrawlBox / BrawlCrate's preview light are much dimmer than the light the game models were made for, and Battle Revolution materials also halve the texture with their diffuse colour (Dialga's body is texture x 0.5 x lighting), so the models looked almost black. The TEV stage that multiplies by the lighting colour gets a TEV scale of x2 (or x4); specular, emission and reflection terms that are added afterwards, alpha, and unlit materials are unchanged. Every lit material of the fifteen sample models has exactly one such stage, in both shader modes. `--light-scale 1` gives the game's own levels.

**Without the game shaders (`--no-shaders`, or untick `Game shaders (decompiled TEV)` in `File > Brawl export contents`):** the BRRES is still MDL0 v9 with the same skeleton, geometry, textures and CHR0 / SRT0 / PAT0 / VIS0 / SHP0, but every material gets one plain TEV stage, the base texture times the lighting colour (colour and alpha), instead of the decompiled game shader. The lighting colour is the material colour (Colosseum / XD diffuse, white for Battle Revolution), lit or unlit and with or without vertex colours as in the game, with the material alpha. Only the base texture is referenced: reflection, mask and detail layers are left out of the material (their TEX0s are still in the file). No CLR0 is written, because it animates shader constants. These materials are what BrawlCrate makes for a new model, so they are easy to edit, but they do not reproduce the game's look (rim light, reflections, the Battle Revolution colour maths).

**Triangle strips (`--tristrip`, or `Triangle strips (tristripper)` in the editor):** objects are drawn with GX triangle strips instead of plain triangle lists.
- Vertices that are identical in every attribute are merged first, so strips can run across mesh seams.
- Triangles that can never cover a pixel are removed: two corners on the same matrix at the same place, or zero area with all three corners on one matrix. No pose can give them area.
- Strips are built inside each matrix group, keeping every triangle's facing; leftover single triangles stay in a list.
- The MDL0 header and object counts report what is actually written.

Strips themselves never change the number of triangles; they send fewer vertex indices for the same triangles. The triangle count drops by the removed degenerate triangles: Lugia 904 → 698 triangles and 2712 → 1058 facepoints; Groudon 981 → 937 and 2943 → 1779; Kyogre 1017 → 868; Rayquaza 1014 → 892; Ho-Oh 891 → 775. The Battle Revolution models have no degenerate triangles (Dialga 2798 triangles, 8394 → 4836 facepoints). `brres_check.py --same-tris list.brres` confirms that each stripped object draws exactly the original's visible triangles with the same facing.

**Name prefixes:** `--bone-prefix` is prepended to every bone name, in the MDL0 and in the CHR0 and VIS0 entries. `--material-prefix` is prepended to every material name and its shader, in the MDL0 and in the SRT0, PAT0 and CLR0 entries. Names are made safe and unique after the prefix is added. Objects, UV sets and textures keep their names. `--vertex-prefix`, `--normal-prefix` and `--color-prefix` are prepended to the MDL0's vertex (position), normal and colour array names, morph-target arrays included. SHP0 entries follow the vertex prefix. `--array-prefix` sets all three at once. In the editor they are the "Vertices / Normals / Colors name prefix" fields under `File > Brawl export contents`.

Which files the samples produce: CHR0 for every animation; SRT0 for every animation with a UV scroll or eye blink (5–11 per model); CLR0 for Dialga (11) and Giratina (13). None of the samples have texture swaps, visibility changes or morph targets, so PAT0, VIS0 and SHP0 were checked with a synthetic test (Kyogre with an added image swap, a bone collapsed to zero scale, and three morph targets).

**T-pose (default; `--rest-pose` turns it off):** the MDL0 bones' SRT values are the T-pose, and every bone's SRT, bind matrix and inverse bind matrix agree. That includes the Colosseum/XD models, whose game bind matrices are relative to the skeleton root. BrawlCrate rebuilds the bind matrices from SRT when a bone is edited, so this is the safe choice for editing. With `--rest-pose`, the bones hold the game's rest pose and the bind matrices the game's bind pose. Every CHR0 animation keys every bone, so bones that an animation doesn't move still return to their rest pose.

**How it was validated.** Neither BrawlBox nor the game could be run here, so `tools/` holds two independent Python checkers written from the format documentation:
- `brres_check.py` parses the whole BRRES and checks sizes, offsets and string tables. It runs the NW4R patricia-tree lookup on every resource group, decodes every object's display list and matrix loads, and checks bone matrices. It then skins the decoded geometry with the decoded CHR0 keys and compares it to the viewer's own OBJ export. All 8 sample models match at rest and at 6 animation frames each, within 0.07% of the model's size.
- `gltf_pose_check.py` skins an exported `.glb` at an animation frame and compares it with the OBJ export. Max deviation is 0.0001 units in both rest and T-pose mode. The glTF meshes are now always bound in the T-pose (the inverse bind matrices are the game's own).
- `tev_sim.py` decodes the material and shader registers and runs a GX TEV simulator on random inputs. It compares the result with the decompiled program (`fsysview brawl ... --tev-test vectors.json`). All 121 shaders match exactly.
- `tev_sim.py file.brres x --anim vectors.json.anim.json` checks the animation files end to end. It rebuilds NW4R's Maya texture matrix from the decoded SRT0 keys and compares it with the game's animated UV transform: max error 5e-8 on all 8 models. It also applies the decoded CLR0 colours to the decoded TEV registers, runs the shader simulator, and compares with the decompiled program under the animated material state: max 0.3/255. With CLR0 ignored, the same check fails by up to 253/255.
- The Dialga eye SRT0 reproduces the raw game curve frame for frame (`tx_wink`: V = 0, 0, 0.125, 0.125, 0.25, 0.25, 0.125, 0.125, 0).
- The synthetic test checks PAT0 keys; VIS0 bits (off for exactly the collapsed frames); and SHP0, by blending the decoded shape arrays with the decoded weights and skinning with CHR0. That matches the viewer to 0.02% of the model's size; without SHP0 it is off by 3%.

## glTF and GLB export (.gltf / .glb)

- **GLB:** `fsysview glb <file> out.glb [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose] [--no-hidden]`, or **File > Export GLB**. One self-contained binary file with the textures inside.
- **glTF:** `fsysview gltf <file> out.gltf [same options] [--embed]`, or **File > Export glTF**. A readable JSON file, `out.gltf`, next to `out.bin` (geometry, skin, animations) and `out_textures/*.png`. With `--embed` (or **glTF: embed the .bin and textures** in the options menu) it is one `.gltf` with the buffer and images as base64 data URIs instead.

`export <file> out.glb` and `export <file> out.gltf` work too. The options (animations, hidden meshes, embedding, scale) are under **File > Export options**. Both forms hold the same scene. Y is up, in game units.

- **Skeleton:** one node per bone, in the T-pose (`--rest-pose`: the game's rest pose).
- **Meshes:** one mesh and one node per game mesh, with the game's normals, every UV layer (`TEXCOORD_0` to `_3`; GX and glTF share the top-left UV origin), vertex colours (`COLOR_0`) and counter-clockwise triangles.
- **Rigging:** one skin with every bone. Up to eight weights per vertex (`JOINTS_1` / `WEIGHTS_1` when a vertex has more than four), normalised. Bones bound with scale are handled as in the FBX export.
- **Morph targets:** each game shape target becomes a morph target with position and normal deltas. Their names are in `extras.targetNames`, which Blender reads.
- **Materials:** metallic-roughness. The base colour comes from the diffuse colour and alpha plus the base texture, with its UV set, wrap or mirror mode and filter. Roughness comes from the shininess. Alpha mode is BLEND for XLU materials and MASK for cut-out ones. Double-sided materials keep it. Unlit Battle Revolution materials use `KHR_materials_unlit`.
- **Animations:** one glTF animation per game animation, with a LINEAR key on every frame for each bone's translation, rotation and scale; channels that never change get one key. `--anim N` writes one animation, `--no-anims` none.
- **Hidden meshes** are kept, flagged with `KHR_node_visibility` and `extras.hidden` (`--no-hidden` leaves them out).

Checked on all fourteen sample models:
- The Khronos glTF validator reports 0 errors and 0 warnings, for `.glb`, for `.gltf` with side files (also with spaces in the name, which become `%20` in the URIs), and for embedded `.gltf`.
- Imported into Blender 5.3 with `tools/fbx_check.py` (which reads `.glb` too), every vertex is within 0.0001 units of the OBJ export, in the bind pose and at frame 7 of an animation.
- On a synthetic shape target (no sample has one), the morph at full weight matches within 0.0001.

## Valve SMD export (.smd)

`fsysview smd <file> out.smd [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose] [--y-up] [--max-weights N] [--no-hidden]`, or **File > Export Valve SMD**. `export <file> out.smd` works too. The options are under **File > Export options**.

Writes:

```
out.smd               reference: nodes, the bind skeleton (time 0) and the triangles
out_<animation>.smd   one per animation: nodes and one skeleton block per frame
out_textures/         the textures (PNG)
```

- **Axes:** Z up, as the Source engine and its tools expect (`--y-up` keeps the game's axes).
- **Skeleton:** the bind skeleton is the T-pose (`--rest-pose`: the rest pose; the triangles are skinned to whichever is chosen). Bone positions and XYZ Euler rotations are in radians.
- **Triangles:** counter-clockwise, each with its material (the game's material name). Vertices carry the game's normals, UV0 (V flipped to SMD's bottom-left origin) and their weights.
- **Weights:** up to four per vertex by default, largest first and renormalised. `--max-weights 3` matches studiomdl's limit.
- **Scale:** SMD bones have no scale. Each frame is written from the bones' world matrices with their scale taken out, so every bone's position and rotation is exact. Only animated scaling of the geometry around a bone is lost. The CLI and status bar say when a model has animated scale, and how much.
- **Not written:** the game's shape targets (SMD keeps them in separate VTA files, which fsysview does not write; no sample model has any), and UV layers beyond the first, which SMD cannot hold.

Checked with `tools/smd_check.py`. It parses the files, checks node order, frame continuity and weight sums, then skins the triangles itself and compares them with the OBJ export. Results on all fourteen sample models:
- **Bind pose:** within 0.0001 units.
- **Frame 7 of an animation without animated scale:** within 0.0005.
- **Models that animate bone scale:** the difference is the geometry those bones scale. Examples: Darkrai up to 2.6 units, Ho-Oh 1.9, Rayquaza 0.3.

## FBX export (.fbx)

`fsysview fbx <file> out.fbx [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose] [--no-embed] [--no-hidden]`, or **File > Export FBX**. `export <file> out.fbx` works too. The options are under **File > Export options**.

The file is binary FBX 7.4 (FBX 2014/2015), which Blender, 3ds Max, Maya, MotionBuilder, Unity and Unreal all read. Y is up and 1 game unit = 1 FBX unit (centimetres). Blender therefore imports it at 0.01 scale unless you set **Scale** in its importer, or use `--scale`.

- **Skeleton:** a LimbNode model per bone, in the T-pose (`--rest-pose`: the game's rest pose; the skin is the same either way). Rotations are XYZ Euler, kept continuous from frame to frame.
- **Meshes:** one model and geometry per mesh, in the T-pose. Each has the game's normals (per polygon vertex), every UV layer (`UVSet0` to `UVSet3`, V flipped to FBX's convention), vertex colours, counter-clockwise triangles, and the material.
- **Rigging:** a Skin deformer per mesh with a Cluster per influencing bone (indices and normalised weights), plus a BindPose.
- **Bind scale:** a bone bound with scale (Lugia's root is bound at 1.5, some HSD bones non-uniformly) has its scale moved into its children's local transforms. That keeps the bind matrices scale-free, which Blender requires; the skinned result is unchanged.
- **Blend shapes:** each game shape target becomes a BlendShape channel with its position and normal offsets.
- **Materials:** phong (lambert + emission for unlit Battle Revolution materials) with diffuse, ambient, specular, shininess and opacity. The base texture is connected to DiffuseColor, and to TransparentColor for XLU materials. Textures are embedded in the file (`--no-embed` leaves them out) and also written to `out_textures/`.
- **Animations:** every animation becomes its own take (AnimationStack), with a key on every frame for the T, R and S of each bone; channels that never change get one key. `--anim N` writes one animation, `--no-anims` none.
- **Hidden meshes** are kept with Visibility 0 (`--no-hidden` leaves them out).

Checked with `tools/fbx_check.py`, which imports the file into Blender 5.3 (the `bpy` module) and compares the deformed vertices with the OBJ export of the same pose. On all fourteen sample models, in the bind pose and at frame 7 of an animation, every vertex is within 0.00011 units. assimp also loads all of them. Blend shapes were checked on a synthetic shape target, because no sample has one: the shape at full weight matches within 0.0001. Materials come through with their embedded textures linked to Base Color.

## COLLADA export (.dae)

`fsysview dae <file> out.dae [--entry N] [--anim N] [--all-anims] [--scale S] [--rest-pose]`, or **File > Export COLLADA** (options under **File > Export options**). `export <file> out.dae` works too.

- COLLADA 1.4.1, Y up, game units.
- **Skeleton:** one joint node per bone with its name, in the T-pose (or the rest pose with `--rest-pose`; the skin is the same either way).
- **Meshes:** one geometry, one skin controller and one scene node per mesh. Positions are in the T-pose. Each mesh has normals (the game's), every UV layer (`TEXCOORD` sets 0 to 3, V flipped to the COLLADA convention), vertex colours (`COLOR`) and counter-clockwise triangles.
- **Rigging:** every bone is a joint of every skin; the inverse bind matrices are the T-pose's; up to four weights per vertex, normalised.
- **Materials:** `profile_COMMON` phong with the base texture as diffuse (wrap and mirror modes kept), ambient, specular, shininess, transparency, `<constant>` for unlit Battle Revolution materials. Double-sided meshes get the MAYA / MAX3D `double_sided` extras. Textures go to `out_textures/`.
- **Animations:** `--anim N` adds one animation to the file (every bone's local matrix on every frame, LINEAR, with an animation clip). `--all-anims` also writes `out_<animation>.dae` for each animation.
- Hidden meshes are kept and tagged with an `fsysview` `<extra>`.

Checked with `tools/dae_check.py`, which loads the file with pycollada and skins it itself: the vertices match the OBJ export of the same pose to within 0.00008 units, in the T-pose and at animation frames, on all nine samples.

## MikuMikuDance export (.pmx + MikuMikuEffect .fx + .emd)

`fsysview pmx <file> out.pmx [--entry N] [--scale S] [--rest-pose] [--no-fx] [--no-hidden] [--fx-per-material]`. MMD models are about 20 units tall; Uxie, Mesprit and Azelf are under 5, so `--scale 4` suits them., or **File > Export MikuMikuDance PMX**.

Writes:

```
out.pmx         the model (PMX 2.0)
out_tex/        textures (PNG)
fx/out_all.fx   MikuMikuEffect shader for the whole model (--fx-per-material: out_fx/<material>.fx)
out.emd         MikuMikuEffect effect map: assigns the .fx to the model
```

**PMX contents**
- MMD is left-handed and its models face -z, so positions and normals are mirrored in z. The game's clockwise triangles are then the clockwise front faces MMD expects.
- **Vertices:** position, the game's normals, UV0, and three additional UVs: 1 = vertex colour, 2 = (UV1, UV2), 3 = (UV3).
- **Rigging:** BDEF1, BDEF2 or BDEF4 (the four largest weights, renormalised).
- **Materials:** one per mesh (MME subsets map to meshes), opaque meshes first, translucent ones after. Each has its diffuse, alpha, specular, shininess, ambient, double-sided flag, base texture, and the reflection layer as a sphere map. The memo names the game material and its `.fx`.
- **Bones:** every bone with its world position, parent, tail (first child) and local axes from the bind pose. All are rotatable, movable and operable.
- **Morphs:** the game's shape targets become vertex morphs. Hidden meshes are written with alpha 0, and each gets a "show <mesh>" material morph (`--no-hidden` leaves them out).
- **Display frames:** Root, 表情 (morphs) and Bones. No rigid bodies or joints.
- The model is named after the Pokémon (the root bone for Battle Revolution models).

**Shaders (.fx).** By default there is one file for the whole model, `fx/<name>_all.fx`, laid out like a stage's `map_all.fx`. Each game material gets its own pixel shader and a technique pair, which MME picks per PMX material through `string Subset`. With `--fx-per-material` (or the option in **File > Export options**), each material gets its own file in `out_fx/` and the `.emd` assigns them one by one. Each shader is the material's decompiled TEV program translated to HLSL (vs_3_0 / ps_3_0). The game's stage listing is included as comments.
- Its constants and texture matrices are baked in. Every texture layer is loaded with `ResourceName`, so multi-texture materials (emission, specular and environment layers, toon ramps) render as in the viewer.
- Lighting follows MMD's light (direction and colour). MMD's default light colour gives fsysview's default lighting, and a **Light scale** slider adjusts it.
- The pixel-engine settings become pass states and an alpha test. Outlines are off, as in the games.
- Material morphs still work: the shader scales its alpha by the material's morphed alpha.

**Effect map (.emd).** MikuMikuEffect's per-model effect file:

```
[Info]
Version = 3

[Effect]
Obj = fx\out_all.fx
```

With `--fx-per-material` it is `Obj = none` followed by one `Obj[n] = out_fx\<material>.fx` line per PMX material.

MME loads it automatically when it has the model's name and sits next to it. It can also be loaded from MME's effect-assignment dialog.

Checked with `tools/pmx_check.py`, which parses every section to the last byte and checks indices, weights, face counts, parents and morphs. Its positions match the OBJ export (mirrored) to within 0.00008 units, and the Battle Revolution triangles are 100% clockwise-front. Every generated `.fx` (94 per-material files across the samples, and the whole-model files of the fifteen models) compiles in `tools/fx_check.py`, which uses glslang's HLSL front end after stripping the effect-framework syntax. No Windows or Direct3D compiler was available to run fxc, and the files have not been loaded in MikuMikuDance itself.

## Texture files (PNG, TGA, DDS, TEX0)

**File > Texture export format** picks the format for **File > Export all textures...**; the texture inspector has the same choice next to its **Export...** button. On the command line: `fsysview textures <file> <dir> [--format png|tga|dds|tex0] [--optimize] [--max-size N] [--mips N] [--tex-format F]`.

| Format | Contents |
|---|---|
| PNG | decoded RGBA |
| TGA | 32-bit uncompressed BGRA with alpha, top-left origin |
| DDS | uncompressed A8R8G8B8, with as many mip levels as the game texture (box-filtered) |
| TEX0 | Brawl texture file as BrawlBox / BrawlCrate export and import it (`.tex0`, with a `.plt0` for C4 / C8 palettes): the game's own GX data, format, mip levels and palette, byte for byte; one file per texture |

Checked: every TGA and DDS opens in Pillow with the same pixels as the PNG; every TEX0 (and PLT0) decodes to exactly the PNG's pixels, with a valid header (version 1, its own name string, data length matching format, size and mips).

**Optimize textures for Brawl** (in the same menu and in **File > Brawl export contents**; `--optimize` for `.tex0` files, `--optimize-textures` for the BRRES export) re-encodes TEX0s for Brawl:
- **Size:** the nearest power of two, at most **Max size** (128 / 256 / 512 / 1024, default 512; `--max-size` / `--max-texture-size`).
- **Format** (`Auto`, or forced with the Format box / `--tex-format` / `--texture-format`, e.g. `CMPR`): grey textures whose alpha is their intensity get I4 when every level is one of I4's 16, otherwise I8; grey with other alpha gets IA8; colour that is opaque or has only on/off alpha gets CMPR; colour with soft alpha gets RGB5A3.
- **Mipmaps:** as many as the game texture (default; `--mips -1`), none (`1`), or a full chain down to 8 pixels (`0`).
- A texture that is already at that size and mip count in a format with no more bits per pixel than the choice (CMPR, C4, I4 ...) keeps the game's data instead of being encoded a second time.

On the samples: Ho-Oh 1 texture re-encoded (its 128x20 RGB565 strip becomes 128x16 CMPR, 5120 to 1024 bytes) and 18 kept; Lugia 4 re-encoded (14942 to 4864 bytes); Palkia's six textures are kept, or with 256 px and full mip chains 176128 to 103680 bytes. All the BRRES files pass `tools/brres_check.py`.

## Importing models (SMD, DAE, FBX, glTF, GLB, PMX)

**File > Open** (or the command line, or drag and drop) also opens `.smd`, `.dae`, `.fbx`, `.gltf`, `.glb` and `.pmx` files. The model opens like a game model: skeleton, skinned meshes, materials, textures and animations, and every exporter works on it, so fsysview also converts between these formats (`fsysview fbx model.glb out.fbx`). An imported file cannot be saved over itself; to put it in the game, see the next section.

| Format | Read |
|---|---|
| SMD | reference SMD (nodes, time-0 skeleton, triangles); animation SMDs named `<stem>_<anim>.smd` next to it load as animations; textures from `<stem>_textures/<material>.png` or `<material>.png`; Z-up converted to Y-up |
| DAE | joints, skin controllers (bind shape matrix, inverse binds), triangles / polylist / polygons / tristrips / trifans, normals, UV sets, colours, profile_COMMON materials and their textures, matrix or TRS animation channels; `up_axis` honoured |
| FBX | binary (6.x / 7.x, compressed arrays) and ASCII; full FBX transform (pivots, pre/post rotation, rotation order, geometric transforms), clusters, blend shapes, layer elements, materials, embedded or external textures, every animation stack; axes from GlobalSettings |
| glTF / GLB | buffers, data URIs, sparse and normalised accessors, skins, morph targets (names from `extras.targetNames`), PBR base colour, unlit, alpha modes, every animation (STEP, LINEAR, CUBICSPLINE) |
| PMX | 2.0 / 2.1: bones, BDEF1/2/4 weights (SDEF and QDEF as linear), materials and textures, vertex morphs; mirrored back to the game's handedness |

**File > Add animations from a file...** adds the animations of another file (SMD, DAE, FBX, glTF, GLB) to an imported model, matched by bone name.

Checked by exporting every sample model and importing it again: T-pose geometry matches within 0.00015 units in all six formats, and animations (frame 7 of each tested clip) within 0.00015 in SMD, DAE, FBX, glTF and GLB. Exceptions: SMD has no bone scale, so models that animate scale differ there (see the SMD export section), and PMX files carry no animations. Files written by assimp and Blender, and the third-party DAEs used for the T-pose references, also import.

## Replacing a game model with an imported one

Open the game archive (`.fsys`, `.pkx`, `.dat`, `.sdr`), select the model, then **File > Replace model with an imported file...** and pick an SMD, DAE, FBX, glTF, GLB or PMX. **Ctrl+Z** undoes it; **Save** writes the archive. On the command line:

```
fsysview replace <game file> <model> <out file> [--entry N] [--no-textures] [--this-entry-only]
```

How it works:
- **Skeleton:** the game skeleton is kept, so the game's animations still play. Imported bones are matched to game bones by name (Blender's `.001` suffixes are ignored); an unmatched bone's weights go to its nearest matched ancestor. Vertices are moved by the difference between where a game joint and its imported counterpart sit, so a model built around a slightly different skeleton still lines up with the game's joints.
- **Materials:** each imported mesh keeps the game material with the same name; otherwise the one its game part used (meshes named `<node> part N`, as fsysview exports them, go back to the same place), otherwise the model's main material. The game's shaders are not changed.
- **Textures** (unless `--no-textures` / the option is off): a base texture whose pixels changed in the imported file is re-encoded into the game texture with the same name, in the game's format and size.
- **Shiny model:** in Battle Revolution archives the shiny model has the same skeleton; it gets the new geometry too, with its own textures (`--this-entry-only` / the option in **File > Replace options** turns this off).
- **Battle Revolution (SDR):** new vertex, weight, UV and face buffers are appended to the model; the vertex layout of each mesh node (including normal/binormal/tangent layouts, whose tangents are computed from the UVs) is kept.
- **Colosseum / XD (HSD):** the old geometry is detached and new display lists are built with up to 10 weight envelopes per shape, one shape group per material, on the joint that owned the most skinned geometry.
- **Check:** after the replacement the archive is parsed again and the new T-pose is compared with the converted vertices; the status bar and the CLI print the largest difference (within 0.00002 units on every sample).

Limits: vertex colours are not written into SDR models; HSD geometry is all attached to one joint (the game skins it as before, but per-joint visibility of the old parts is lost); a model with many more vertices than the original makes the archive larger, and the game's memory budget for a Pokémon model is unknown.

## Bone editing (add, duplicate, rename, remove)

Right-click a bone in the scene tree, or use the buttons in the bone inspector (also **Edit → Selected bone**):

| Command | What it does |
|---|---|
| **Rename...** | Stores the new name in the file (HSD: the joint's name field; SDR: the node's name string). |
| **Add child bone...** | A new joint under the clicked bone, with a rest position / rotation / scale relative to it. |
| **Move up / Move down** | Swaps the bone with its previous / next sibling (also Alt+Up / Alt+Down, or the arrow buttons in the bone inspector; CLI `--move-up BONE`, `--move-down BONE`). Only the order changes: transforms, weights and animation stay the same, and the animation trees are re-linked to match. |
| **Move to another parent...** | Puts the bone, with everything below it, under a bone you pick (filterable list), or drag a bone onto another one in the scene tree. The bone keeps its world transform in the rest pose and on every animation frame: its rest pose and animation are re-expressed relative to the new parent and baked per frame. Skinned meshes are unaffected. If skinned (envelope) meshes are drawn below it on Colosseum/XD and its skeleton frame would change, it becomes a skeleton root so those meshes keep their frame. To shift a bone's position instead, edit its Translation / Rotation / Scale fields in the bone inspector. |
| **Insert parent bone...** | A new joint between the clicked bone and its parent (or above the root). You can place it at the bone's position (the default) or give a transform relative to the old parent. The bone keeps its world transform; when the new parent isn't at the identity, the bone's rest pose and animation are rebased onto it. On PBR mesh nodes the new parent must sit at the identity, since mesh nodes keep no transform. |
| **Duplicate...** | A copy of the joint next to the original. It shares the original's animation, so it moves with it. Meshes stay on the original. |
| **Duplicate with children** | The same, for the joint and every joint below it. |
| **Remove (parts and children move to the parent)** | Skin weights and mesh parts of the bone go to its parent. Child bones are re-parented and keep their animation: their motion is baked on every frame of every animation (HSD: float FOBJ tracks; PBR: 60 fps sampled tracks, the format the game uses). |
| **Remove and delete the parts weighted only to it** | Triangles whose three corners are weighted only to the bone are deleted, and so are rigid parts drawn by it. Everything else is handled as above. |

The edits change the entry itself. The viewer, every export (glTF, OBJ, Brawl BRRES) and **Save** (the .fsys) therefore all see the same skeleton. Ctrl+Z undoes an edit. For PBR, where every archive holds a normal and a shiny model with the same skeleton, the edit goes to both by default. Untick **Edit matching models too** to edit only the selected one.

What stays exactly in place:
- After an **add** or **duplicate**, every existing bone and triangle is unchanged.
- After a **remove**:
  - All other bones keep their world transform at rest and on every frame.
  - Triangles not weighted to the removed bone don't move.
  - Vertices that were weighted to it now follow the parent. They are exact in the bind (T) pose, where the parent takes over.
  - Rigid meshes and the removed bone's own envelope meshes are re-expressed for their new owner. That includes sysdolphin's per-owner pre-matrix, and the single-joint envelopes of skeleton-root owners.

Command line (edits run in order; a bone is an index or a name from `fsysview bones <file>`):

```
fsysview bones pkx_groudon.fsys                                   list the skeleton
fsysview bones pkx_483.fsys out.fsys --rename neck_a NeckA --add head_a horn_tip --at 0,5,0 --rot 0,0,30
fsysview bones pkx_488.fsys out.fsys --move ct_bust head --move tail1 hips --move-up wingR1
fsysview bones pkx_488.fsys out.fsys --insert-parent cresselia trans_root --insert-parent neck neck_base --at-bone
fsysview bones pkx_lugia.fsys out.fsys --duplicate-tree JOBJ_64 --as wing_copy --remove JOBJ_70 --remove-delete JOBJ_10
          options: --entry N, --this-entry-only (PBR: do not mirror the edit to the shiny / normal twin)
```

Edits that are refused, with the reason given:
- The root bone cannot be removed or duplicated.
- A **hidden** bone that draws its own meshes cannot be removed with "move to parent", because the meshes would become visible. Use "delete parts" instead.
- PBR mesh nodes can't be removed or duplicated.
- A PBR bone can't be removed if no joint above it can take over its skin weights. In the samples that is only `root`, whose parents are null nodes.

Approximations, each reported as a note when it happens:
- **Non-uniform scale:** when the removed bone scales non-uniformly (Ho-Oh's squash-and-stretch, Groudon's `JOBJ_60`), its children's combined transform has shear. A joint can't store shear, so those frames are approximated.
- **Removed skeleton roots:** the role passes to the bone's children.
- **Unnamed joints:** Colosseum/XD joints have no names (listed as `JOBJ_n`, which is their tree index). The first structural edit stores these names in the file, so they don't shift when the tree changes.
- **Unused PBR ids:** a removed PBR bone leaves its id unused. Other bones keep their ids, which the weight tables and other nodes refer to.
- **Joint indices:** the PKX header and animation table contain a few small numbers that may be joint indices; they are left unchanged. Adding or removing a joint shifts the tree index of the joints after it.

How it was checked:
- `tools/bone_edit_test.cpp` applies an edit, saves the .fsys, reads it back from disk and compares the result with the original model (bones matched by name):
  - world matrices at rest and on 7 frames of every animation;
  - skinned triangles at rest, in the bind pose and on animation frames;
  - expected bone and triangle counts.
- It ran on every bone of all nine samples (the original eight plus Cresselia) with remove, remove + delete parts, duplicate, duplicate with children, add, rename, insert parent at the identity, and insert parent with a rotation, offset and scale: 5,768 edits.
  - Moving every bone under a distant bone was run on all nine samples as well: 696 passed, none failed, 25 refused (roots and PBR mesh nodes).
  - Moving every bone up and down: 738 passed, none failed; the 704 refusals are bones that were already first or last among their siblings.
  - Results: 5,638 passed and none failed. The other 130 were the documented refusals (root bones, hidden mesh joints, PBR mesh nodes, and PBR joints with no joint above to take their weights, e.g. `root` and Cresselia's `hips`).
  - Approximated runs: only the non-uniform-scale cases, which are reported as notes.
- Edited models also pass the BRRES checker (rest and animated CHR0 poses) and the glTF pose check.
- **Not tested on hardware:** the results have not been run on a console or emulator. New data is appended in the same formats the game files use; the game's own loader may still be stricter about details that can't be checked here.

## 3ds Max importer (fsysview_import.ms)

`fsysview_import.ms` imports .fsys archives from all three games into 3ds Max (2014 or newer). Use **MAXScript → Run Script...**, then:
1. Point it at `fsysview.exe` once; it's found automatically when it sits next to the script.
2. **Open .fsys...** converts the archive and lists its models. A Battle Revolution archive has a normal and a shiny model.
3. Choose an animation, or none, and the options, then press **Import**.

What gets imported:

| Part | In 3ds Max |
|---|---|
| Skeleton | Max Bones in the bind (T) pose the meshes were modelled in, linked in their hierarchy, all under a `<model>_root` helper. With no animation chosen, you can use the rest pose instead. |
| Meshes | Editable meshes with UVs and vertex colours. Vertices split only for UVs are welded, so smoothing runs across UV seams. Hidden parts (alternate meshes on hidden joints) are imported but hidden. |
| Skinning | A Skin modifier with the game's weights (up to 4 per vertex), envelopes and rigid parts included. |
| Bones | Max bones in the bind pose, yellow wireframe by default. A bone reaches its child only when the child lies along the bone's X axis; other bones (roots, control and effect bones) keep the short "Bone size" length. |
| Materials | Standard materials: diffuse / ambient / specular colours, the base texture (PNG) with tiling and mirroring, and material alpha. Mirrored textures (Palkia's body) are written as a double-size PNG (the image plus its mirror image) with plain tiling and halved UVs, because Max's own Mirror flag also doubles the tiling and would show the wrong part of the texture. XLU and cut-out materials get an opacity map from the texture alpha. Unlit PBR materials (Cresselia's wings) get full self-illumination. |
| Animation | One animation, or all of them back to back with a frame tag at the start of each. Every bone is keyed on every frame at the game's frame rate, with the frame rate set to match. |

T-pose:
- Without an animation the skeleton comes in the T-pose (the bind pose the meshes were modelled and skinned in), or the rest pose if chosen.
- **Key a T-pose on frame 0** puts a T-pose key on frame 0 and starts the animation(s) on frame 1, with a "T-pose" frame tag.
- After an import, the **T-pose** and **Rest pose** buttons switch the skeleton between the two. When the bones are animated, they key the pose on the current frame instead, so the animation isn't shifted.

Options: scale, bone display size, Skin modifier on or off (off links each mesh to its owner bone), bone hierarchy on or off, and whether hidden parts are imported.

**Yellow wired bones** (on by default, remembered): the bones are drawn as yellow wireframe in every viewport mode, including Realistic, and are not rendered. They use a self-illuminated Standard material with Wire on (`fsysview_wire_bones`). Untick it for solid orange bones. After an import, the **Yellow wired bones** and **Shaded bones** buttons switch the last imported skeleton between the two (undoable).

**Game normals** (on by default): sets the game's own vertex normals as explicit normals, so shading and hard edges look as they do in the game rather than as Max's smoothing groups would make them. They go through an Edit Normals modifier that is collapsed into the Editable Mesh, below the Skin modifier, so the normals deform with the skin. The `.fvm` file (version 2) stores them in the bind pose; `tools/fvm_check.py` confirms they match fsysview's OBJ export to within 1e-6.

How it works:
- The script runs `fsysview.exe max <file.fsys> <folder>`. This writes one `.fvm` file per model plus its textures as PNG, in `<archive>_fsysview` next to the .fsys, or in the temp folder if that one can't be written.
- The script then builds the scene from those files.
- The decoding is the same reverse-engineered code the viewer and the other exports use. The file layout is described in `src/export/exporters.cpp` (`exportMax`), and the data is already converted to Max's Z-up axes.

Checked:
- `tools/fvm_check.py` reads an `.fvm` exactly as the script does and poses it with 3ds Max Skin math. It then compares the result with fsysview's own export of the same pose.
- All nine sample archives match in the bind pose, the rest pose and on animation frames, to within 0.0001 units.
- The MaxScript itself could not be run here (no 3ds Max). Report any error it prints in the MAXScript Listener.

Limits:
- Shear can't be stored in Max bone keys. The only case is bones under a non-uniformly scaled parent (e.g. Groudon's `JOBJ_60` animation); untick "Link bones" to key every bone in world space instead.
- Material effects beyond the base texture are not rebuilt in Max materials. That covers the extra TEV stages, environment / specular maps and texture animation.

## Building

Requirements: CMake ≥ 3.16, a C++17 compiler, OpenGL 3.3. GLFW is used from the system if found; otherwise it is downloaded automatically (needs `git`). Dear ImGui, glad and stb are bundled in `third_party/`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

- **Windows, Visual Studio solution:** open `fsysview.sln` in Visual Studio 2022 (toolset v143, "Desktop development with C++"), pick `Release | x64` and build. Nothing needs to be downloaded or installed:
  - The solution has five projects: `fsysview` (the program), `fsyscore` (formats, editing, export), and the bundled `imgui`, `glad` and `glfw` (GLFW 3.4, Windows backend, in `third_party/glfw`).
  - Output goes to `bin\x64\Release\fsysview.exe` and intermediates to `obj\`.
  - The debugger's working directory is the solution folder; set command arguments (e.g. a `.fsys` path) in the `fsysview` project's Debugging properties.
  - For Visual Studio 2019, retarget the projects to v142 when asked.
- **Windows, CMake:** open the folder in VS ("Open Folder") or run the two commands above from a Developer prompt. The bundled GLFW is used on Windows when no installed one is found.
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
fsysview glb <file> out.glb [--anim N | --no-anims] [--scale S] [--rest-pose] [--no-hidden]
                                               GLB: skeleton, skin, morph targets, materials, embedded textures, animations
fsysview gltf <file> out.gltf [same options] [--embed]
                                               glTF JSON + .bin + PNGs (--embed: one file with data URIs)
fsysview export <file> out.obj [--anim N --frame F] [--rest-pose]
fsysview smd <file> out.smd [--anim N | --no-anims] [--scale S] [--rest-pose] [--y-up] [--max-weights N]
                                               Valve SMD: reference + one animation SMD per animation, textures
fsysview fbx <file> out.fbx [--anim N | --no-anims] [--scale S] [--rest-pose] [--no-embed] [--no-hidden]
                                               binary FBX 7.4: skeleton, skin, blend shapes, materials, embedded textures, takes
fsysview dae <file> out.dae [--anim N] [--all-anims] [--scale S] [--rest-pose]
                                               COLLADA: skeleton, skinned meshes, normals, UV layers, colours, materials, animations
fsysview pmx <file> out.pmx [--scale S] [--rest-pose] [--no-fx] [--no-hidden] [--fx-per-material]
                                               MikuMikuDance PMX 2.0 + MikuMikuEffect .fx shaders + .emd effect map
fsysview replace <game file> <model> <out file> [--entry N] [--no-textures] [--this-entry-only]
                                               replace a game model with an SMD / DAE / FBX / glTF / GLB / PMX file
  <file> may also be an .smd / .dae / .fbx / .gltf / .glb / .pmx model: info, render and every exporter work on it
fsysview tpose-check <file> reference.dae [-v] compare the T-pose skeleton with a COLLADA skeleton
  (any command) --tpose-ref ref.dae | --no-tpose-refs   T-pose reference skeleton for controller bones
fsysview replace-texture <file> <entry> <tex#> new.png out.fsys [--keep-palette]
fsysview replace-entry <file> <entry> raw.bin out.fsys
fsysview shaders <file> <dir>                 decompiled TEV listing + GLSL per material
fsysview repack <file> out.fsys                rebuild + verify
fsysview bones <file> [out.fsys EDITS...]      list the skeleton, or rename / add / duplicate / remove bones
                                               (--rename B NAME, --add PARENT NAME [--at X,Y,Z --rot X,Y,Z --scale X,Y,Z],
                                                --insert-parent B NAME [--at ... | --at-bone], --move B NEWPARENT,
                                                --duplicate B, --duplicate-tree B [--as NAME], --remove B, --remove-delete B)
fsysview brawl <file> out.brres [--entry N] [--name NAME] [--no-anims] [--rest-pose]
                                               Brawl BRRES: MDL0 v9 + shaders, TEX0/PLT0, CHR0 v4, SRT0 v4,
                                               PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3
                                               [--no-chr0 --no-srt0 --no-pat0 --no-clr0 --no-vis0 --no-shp0 | --only LIST]
fsysview render <file> out.png [--entry N] [--anim N] [--frame F] [--size W H]
                                [--yaw D] [--pitch D] [--shiny] [--skeleton] [--wire] [--rest-pose]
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
| Right-click a bone | rename, add child, duplicate, remove |

**File dialogs.** Open, save, export and import use the system's file dialog: the Windows Explorer dialog, or zenity / kdialog on Linux. Each has file-type filters ("All Supported Formats", one entry per format, "All Files"), and opens in the current file's folder with the export name filled in. Without zenity or kdialog, or with **View > Use the system file dialog** off, fsysview uses its built-in dialog.

How the editor is laid out:
- **Scene panel (left):** archive entries (for PBR: normal and shiny), container data, the bone hierarchy, meshes with visibility toggles, materials, textures and animations.
- **Inspector (right):** edits whatever is selected. Every field writes into the file; hover a field for notes on its bits and values.
- **Unsaved changes:** shown in the menu bar and with `*` on the entry.
- **Panel sizes:** drag the edge between the viewport and the Scene panel, the Inspector or the timeline/status area to resize it. Double-click an edge to put that panel back to its default size; **View > Reset panel sizes** resets all three. The sizes are kept in `imgui.ini` for the next run.

## How editing works

Every editable value remembers its byte offset inside the decompressed entry. An edit patches those bytes and re-parses the model, so structure sizes don't change. Bone edits are the exception. They append new structs to the entry and re-link the existing ones. For HSD this means the pointer and relocation tables are regenerated and the PKX container is re-assembled around the new DAT. For PBR, new structs are appended at absolute offsets. Value edits also mean:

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
src/util      binary I/O, LZSS, math, PNG I/O, small XML and JSON readers
src/formats   fsys, gxtexture, hsd (Colosseum/XD), pkx, sdr (PBR), datfile (editable HSD .dat)
src/edit      bone editing: bone_edit (API, PKX splice), bone_edit_hsd, bone_edit_sdr;
              replace_model = replace a game model with an imported one
src/import    importers: smd, dae, fbx (binary + ASCII), gltf (.gltf / .glb), pmx; import.cpp builds the model
src/scene     unified model, pose evaluation, skinning, Document (editing),
              tev.cpp = shader decompiler (TEV programs -> listing / GLSL / MME HLSL),
              tpose_ref = reference T-pose skeletons (tpose_refs_data.cpp: the nine built-in ones)
src/render    OpenGL renderer + GX-style shader
src/export    OBJ / PNG exporters, text dumps, gltf.cpp = glTF / GLB writer,
              brres.cpp = Brawl BRRES writer (MDL0 v9, TEX0, PLT0, CHR0, SRT0, PAT0, CLR0, VIS0, SHP0),
              collada.cpp = COLLADA writer, fbx.cpp = binary FBX 7.4 writer, smd.cpp = Valve SMD writer, mmd.cpp = PMX 2.0 + MME .fx / .emd writer
maxscript     fsysview_import.ms: 3ds Max importer (uses fsysview.exe max)
tools         independent BRRES checker and GX TEV simulator (Python), bone edit test (C++),
              dae_check / fbx_check (Blender, FBX and glTF) / smd_check / pmx_check / fx_check (exports), make_tpose_refs (built-in T-pose table)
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

## Previews

<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/df5c7852-05f6-44a9-abba-63259cccd6c8" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/4f720d3f-d87a-42fa-942a-716a4ce79248" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/80197030-e703-4674-b58c-04caae0a6aa1" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/69074381-ace0-438a-8441-8d226cf09619" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/e406d469-f811-4895-8e5d-8f695670363f" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/6ddc3076-8cd8-45d5-a8d0-29a11d5720b3" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/ebb357a6-82ed-4574-8842-8c80e21d952d" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/56cba470-5f09-4767-a82a-76a46c82523f" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/a09c0425-ac47-4059-965b-c157ebf7e846" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/f4b9dfdb-286e-480d-9adf-0ea62a709a55" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/67ff5ff6-14c6-4187-a586-572f6b030459" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/57288e45-d7b2-4265-88f8-619de9a20a65" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/c5d82f5c-61d5-4269-897e-09fb06473704" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/1c18f280-97c9-4a9f-8350-cd5057d5d9ca" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/f4367b8b-b007-4caf-a670-a1ea64b9b9ad" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/c274145a-413c-4b81-a201-245e169e9232" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/3099885c-cec9-4b75-b8de-93b8fb1cb54c" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/82ea9802-fd76-4809-942a-b5f57069e782" />


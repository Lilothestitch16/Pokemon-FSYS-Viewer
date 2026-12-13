# MDL0 v9 / CHR0 v4 export — implementation plan (research complete)

Target: add `export mdl0` / `export chr0` to fsysview, writing **Super Smash Bros. Brawl**
BRRES resources: MDL0 **version 9** (models) and CHR0 **version 4** (animations), with
materials, TEV shaders, textures and skinning. Plus a viewer "rest pose / no pose" toggle.

All binary layouts below were read from BrawlCrate / BrawlLib sources
(`BrawlLib/Wii/Models/*`, `BrawlLib/SSBB/ResourceNodes/MDL0/*`,
`BrawlLib/Wii/Animations/*`, `BrawlLib/SSBB/Types/TEX0.cs`), not from memory.

---

## 1. Container: BRRES root group

Every exported file is a standalone BRRES (`.brres`) holding one or more resource groups.

```
BRESCommonHeader (0x10): tag "bres"(0x62726573) | size | version 0x0100 | bresOffset(0)
Root group (0x18):       totalSize | numEntries | ResourceEntry first
ResourceEntry (0x10):    id(charIndex<<3|charShift) | flag | leftIndex | rightIndex
                         | stringOffset (rel to root) | dataOffset (rel to root)
String table:            strings, each preceded by a 4-byte length+1 (BRESString)
```

Group strings are `"Root"`, `"MDL0"`, `"Tex"`, `"CHR0"`. Resource entries are sorted
case-insensitively by name; the tree is written as a balanced BST (`leftIndex`/`rightIndex`
are 1-based entry indices, `0xFFFF` = none) — BrawlCrate's `ResourceEntry.Build()` does
this, and Brawl's loader expects the tree, not a flat list.

## 2. MDL0 v9 (model)

`MDL0Header` (0x10): common header + `offsetToSection[11]` (bones, vertices, colors,
uvs, normals, materials, shaders, objects, textures, palettes, unknown/user data).
Version word = `9`.

Then the node table: `numEntries` (u32) followed by that many u16 node indices — the
bones that are roots / used as matrix nodes, in order. Objects reference bones by this
index (`_nodeId`), not by bone index.

### 2.1 Bones (`MDL0Bone`, size 0xD0 + user data)
`headerLen, mdl0Offset, stringOffset, index, nodeId, flags(0x11F), bbFlags, bbIndex,
scale(BVec3), rotation(BVec3, radians), translation(BVec3), extents(MinX..MaxZ 6 floats),
parentOffset, firstChildOffset, nextOffset, prevOffset, userDataOffset,
transform(bMatrix43 3x4), transformInv(3x4)`.
Offsets are relative to the bone itself; parent/child/sibling offsets are set by
`CalculateOffsets()`.

### 2.2 Vertex assets
`MDL0VertexData`: `dataLen | mdl0Offset | index | numEntries(u32) | 8x MDL0VertexDescriptor`,
then per-entry 3x `Vector3` (position/normal/UV) float data, 0x20-aligned per entry.
Descriptor = `MDL0VertexDataEntry { type(u8), divisor(u8), stride(u8), padding, 3x 0xFFFFFFFF }`.
For Brawl v9 the safe choice is **float32, stride 0x0C** for positions/normals/UVs
(the encoder supports fixed-point, but floats are always accepted).

### 2.3 Objects (`MDL0Object`, size 0x64 in v9)
`totalLength, mdl0Offset, nodeId, CPVertexFormat(lo,hi), XFVertexSpecs,
definitions(PrimDataGroup), primitives(PrimDataGroup), arrayFlags, flag, stringOffset,
index, numVertices, numFaces, vertexId, normalId, colorIds[2], uids[8]`
(v9 has no fur ids; `nodeTableOffset = 0x64`).

* `definitions` (0x80 bytes) sits at `_tableLen - 0x18`; holds `UVATA/UVATB/UVATC`
  (vertex attribute formats) plus `VtxFmtLo/VtxFmtHi/VtxSpecs` copies.
* `primitives` sits at `_tableLen + 0xBC`.
* Between them: the weight (node) table — `u32 count` then `u16 nodeIndex[]` for
  weighted objects, written at `WeightIndices(version)` (offset 0x64 in v9).

`CPVertexFormat` packing (`PrimitiveManager.ShiftVtxLo/Hi`):
```
lo = posNrmMtxId | (texMtxIdMask << 1) | (posFmt << 9) | (nrmFmt << 11)
     | (col0Fmt << 13) | (col1Fmt << 15)
hi = tex0Fmt | tex1Fmt<<2 | ... | tex7Fmt<<14      // XFDataFormat per attribute
```
`UVATA/UVATB/UVATC` pack `GXCompCnt`/`GXCompType`/shift per attribute
(`ShiftUVATA/ShiftUVATB/ShiftUVATC`, bit 30 and 31 of A/B are always 1).

Display lists: a group starts with the matrix-loading commands
`0x20 <node u16> 0xB0 <offset>` (position matrix), `0x30`/`0xB0` for texture matrices
when weighted, then per facepoint the attribute bytes in descriptor order
(`0x80` load-index-A etc.), then `GXListCommand` primitives:
`0x80..0x83` load index, `0x90` quads, `0x98` triangles, `0xA0` tri fan, `0xA8` tri strip,
`0xB0` lines, `0xB8` line strip, `0xC0` points — each followed by a `u16` count and
`count * stride` bytes of facepoints.

### 2.4 Materials (`MDL0Material`, 0x414 bytes + refs + user data + 0x180 display list)
```
dataLen, mdl0Offset, stringOffset, index, usageFlags,
numTexGens, numLightChans, activeTEVStages, numIndTexStages, cull,
depthTestBeforeTexture, lightSet, fogSet, pad,
indirectMethod[4], normMapRefLight[4],
shaderOffset, numTextures, matRefOffset, dataOffset1(user), dataOffset2(display list)
```
Layout: header (0x414) → `MDL0TexSRTData` at `0x1A0 + (matRefOffset ? matRefOffset&0xF : 4)`
(8 + 8*20 bytes of `TextureSRT`, then 8*52 bytes of `TexMtxEffect`) → lighting at
`0x3E8 + same` (`MDL0MaterialLighting`: 2 channels of `flags, c0, c1, colorCtrl0,
colorCtrl1`) → texture refs (`MDL0TextureRef`, 0x34 each) → user data →
display lists (0x180: `MatModeBlock` 0x20, `MatTevColorBlock` 0x40,
`MatTevKonstBlock` 0x40, `MatIndMtxBlock` 0x60, then 0x60 of XF commands at +0xE0).

`MDL0TextureRef`: `texOffset, pltOffset, texPtr, pltPtr, index1, index2, uWrap, vWrap,
minFltr, magFltr, lodBias, maxAniso, clampBias, texelInterp, pad` (offsets relative to
the ref). `MatModeBlock.Default` = alpha-func 0xF361 / zmode 0x4061 / mask 0xFE61 0xFF 0xE3 /
blend 0x4161 / const-alpha 0x4261, 7 pad bytes.

XF flag block at display list + 0xE0, 12 bytes per texture layer:
`0x10, 0x0000, 0x1040+i, XFTexMtxInfo` then `0x10, 0x0000, 0x1050+i, XFDualTex(mtx, 0)`,
`mtx += 3`. For imports BrawlCrate forces `TextureMatrix = Identity`, `SCNCamera/-Light = -1`,
`MapMode = TexCoord`, texgen `ST/AB11/Regular/TexCoord0/scale 0`.

### 2.5 Shaders (`MDL0Shader`, always 0x200 = 512 bytes)
`dataLength(512), mdl0Offset, index, stages, pad[3], ref0..ref7 (s8), pad[2]` then
`KSelSwapBlock` (0x40) at +0x20 and up to 8 `StageGroup` (0x30 each) at +0x80.
`StageGroup`: `mask(0x61,0xFE), ksel(0x61,0xF6+i), tref(0x61,0xF7+i),
evenColorEnv(0x61,0xC0+2i), oddColorEnv(0x61,0xC1+2i), evenAlphaEnv(0x61,0xC2+2i),
oddAlphaEnv(0x61,0xC3+2i), evenCmd(0x61,0xE0+i), oddCmd(...)`, each command being
`reg(u8) mem(u8) value(u24)` (BP commands are 5 bytes, padded to 8 in this struct).
Unused odd stage keeps `0x00 0x00 0x00 0x00 0x00`.
`KSelSwapBlock.Default` (swap mode / ksel0..7 / IREF) is copied verbatim.

TEV stage values come straight from `fv::tev::Program` (fsysview already reconstructs the
sysdolphin / SDR TEV program): `cop`, `aop`, `cbias`, `abias`, `cscale`, `ascale`,
`cclamp`, `aclamp`, the four `ca..cd` / `aa..ad` selectors, `ksel`, `tref`
(`texMapId`, `texCoordId`, `texEnabled`, `colorChan`), plus konst colours from
`Program::consts` (material diffuse/ambient/specular/alpha are dynamic — they stay as
`Konstant` registers, matching BrawlCrate's `MatTevKonstBlock.Default`).

### 2.6 Textures (`TEX0`, v1 for Brawl)
`BRESCommonHeader | headerLen(0x40) | stringOffset | hasPalette | width | height |
pixelFormat | levelOfDetail | minLod | maxLod | origPathOffset | pad[3]`, then
mip chain, each level `alignUp(w, bw) * alignUp(h, bh) * bpp / 8` bytes.
Formats and block sizes (BrawlLib `TextureConverter` subclasses):
`I4 4bpp 8x8`, `I8 8bpp 8x4`, `IA4 8bpp 8x4`, `IA8 16bpp 4x4`, `RGB565 16bpp 4x4`,
`RGB5A3 16bpp 4x4`, `RGBA8 32bpp 4x4` (alpha row then colour row, 32 bytes each),
`CMPR 4bpp 8x8` (4 DXT1 sub-blocks, colour0/colour1 u16 then 2-bit indices).
fsysview's `gx::encode()` already produces exactly these byte layouts, so a TEX0 is
just header + `gx::encode(fmt, rgba, w, h)` output (mips via `gx::halfSize`).

### 2.7 Section order in the file
`MDL0 header` → node table → bone table → vertex data → normal data → colour data →
UV data → material table → shader table → object table → texture table → palette table,
each section 0x20-aligned, offsets relative to the MDL0 header.

## 3. CHR0 v4 (animation)

`CHR0v4` (0x28): `BRESCommonHeader | dataOffset(0x28) | stringOffset | origPathOffset |
numFrames(u16) | numEntries(u16) | loop(i32) | scalingRule(i32)`.

Group (0x18) + one `ResourceEntry` per animated bone. Each entry:
`CHR0Entry { stringOffset, code(u32) }` followed by 9 `i32` slots
(scale x/y/z, rot x/y/z, trans x/y/z) — each slot is either a **float** (fixed value,
`code.GetIsFixed(i)`) or a **relative offset to the keyframe block**.

`AnimationCode` (u32) bits: `0` always set; `1` identity; `2` ignore rot+trans;
`3` ignore scale; `4..6` isotropic scale/rot/trans; `7..9` use model scale/rot/trans;
`10..12` scale-compensate apply/parent, classic-scale-off; `13..21` fixed flags for
Sx..Tz; `22..24` exists flags; `25..26` scale format; `27..29` rotation format;
`30..31` translation format. BrawlCrate default = `0x3FE07F`.

Keyframe block formats (`AnimationCode.AnimDataFormat`):
| fmt | header | entry | size |
|---|---|---|---|
| I4 (1) | 16 B: `numEntries u16, 0, frameScale f32, step f32, base f32` | 4 B `(index<<24)|((step&0xFFF)<<12)|(tangent*32 clamped ±2048 & 0xFFF)` | 16 + 4n |
| I6 (2) | 16 B (same shape) | 6 B `index<<5 u16, step u16, tangent*256 s16` | align4(16 + 6n) |
| I12 (3) | 8 B: `numFrames u16, 0, frameScale f32` | 12 B `index u16, pad, value f32, tangent f32` | 8 + 12n |
| L1 (4) | 8 B `step, base` | one u8 per frame, padded to 4 | align4(8 + frames) |
| L4 (6) | — | `frames * f32` | frames*4 |

`frameScale = 0x3F7FFFFF / (lastKeyFrame - firstKeyFrame)` (i.e. 1-epsilon over range).
Choosing the format: compute floor/ceil of the values, `step = (max-min)/span`, pick the
largest span whose worst error ≤ 0.0005 (span 4095 → I4, 65535 → I6) and whose tangents
survive `tanError = 0.001` (I4: ×32 clamped, I6: ×256); otherwise I12 (lossless);
rotation with `frameSpan < 4` may use L1. Per BrawlCrate `EvaluateCHR0Group`:
`scaleSpan = group==1 ? 255 : maxIndex<=255 ? 4095 : maxIndex<=2047 ? 65535 : -1`,
then format rules at the end of that function.

Frames: CHR0 `numFrames` counts keys, so fsysview's 60 fps float frames are resampled
to `round(frameCount)` integer frames (one key per frame → no interpolation loss).

## 4. Viewer: "no pose"

`fv::Pose` already separates skeleton pose from morphs. Add `ViewSettings::restPose`
(or a `PoseMode { Animated, RestPose, NoMorphs }`), and in `App::frameUpdate` use
`restPose(*m, pose)` instead of `evaluatePose()` when enabled; also force
`vs.morphOverride[i] = 0` so morphs are neutral. Expose it as a timeline checkbox
("No pose (bind pose)") next to `Loop`, plus `--no-pose` in the CLI render options.

## 5. Work remaining (files to add / touch)

1. `src/export/brres.h/.cpp` — BRRES writer: string table, group + BST entries,
   `bres()` assembler.
2. `src/export/mdl0.cpp` — `writeMdl0(Model&)`: bones, vertex assets (float),
   objects + display lists, materials + display lists, shaders from `tev::Program`,
   TEX0 textures via `gx::encode`.
3. `src/export/chr0.cpp` — `writeChr0(const Model&, const Animation&)`: keyframe
   compression as above.
4. CLI: `export out.brres --mdl0`, `export out.chr0`, `export out.brres --chr0 <index>`;
   GUI: `DP_MDL0` / `DP_CHR0` dialog purposes + menu items + help text.
5. Viewer: `ViewSettings::noPose` + timeline checkbox + `--no-pose`.
6. Tests: round-trip by re-reading with `Document::open` after adding a BRRES reader
   (currently only FSYS/PKX/DAT/SDR are read, so verification needs a small BRRES
   reader or a manual hexdump check against BrawlCrate's own output).

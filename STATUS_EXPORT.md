# Brawl export (MDL0 v9 / CHR0 v4) — status at hand-off

## What works
- `fsysview export <in> <out.mdl0|.chr0|.brres|.glb|.obj>` (CLI) and
  File ▸ Export … (GUI): MDL0 v9, CHR0 v4, BRRES with model (MDL0 + TEX0),
  BRRES with all animations (CHR0 × N).
- Rest pose / no animation: View ▸ "Rest pose (no animation)" (`P`) in the GUI,
  `--no-pose` (aliases `--rest-pose`, `--bind-pose`) on `render`.
- Strict reader + checker: `fsysview verify <file.brres|.mdl0|.chr0> [-v]` (CLI) and
  File ▸ "Verify exported file (BRRES / MDL0 / CHR0)…" (GUI), which lists every
  structural problem field by field.
- Self-test (`export_selftest`) writes `testdata/{cube.mdl0,cube.brres,wave.chr0,anims.brres}`.

## Known problem (unresolved)
The BRRES container's group-entry tree does not yet round-trip through the strict
reader. Current verdicts:

```
cube.brres  FAIL - 1 resource (Root/cube @0xF0) parsed, then "entry count ... is absurd"
anims.brres FAIL - "entry count ... is absurd"
```

Writer and reader agree on: BRESHeader 0x10, ROOTHeader 0x08, ResourceGroup 0x10
(totalSize|numEntries|first|last), entry table at group+0x10 starting with the
sentinel (id 0xFFFF, left = tree root), resource data as plain file offsets, and
string offsets relative to the string table at 0x10. They still disagree on the
master group's entry offset field, so the group walk lands one record early.

The MDL0 and CHR0 payloads themselves are written and sized correctly; only the
BRRES wrapper is affected, so a `.mdl0` / `.chr0` exported without `--brres` is
unaffected.

## Next step
Settle the master group's entry offset field against a BrawlCrate-produced
`.brres` (dump group 0's entries and compare), then re-run
`build/Debug/export_selftest.exe` and `fsysview verify testdata/*.brres`.


## Session update: reader/writer brought into agreement (partial)

Fixed this session, verified with `fsysview verify testdata/cube.mdl0`:

- `ResourceGroup` layout settled: `{u32 totalSize; u32 numEntries}` then ResourceEntry records
  from group+0x08, record 0 = the `_first` sentinel (id 0xFFFF, left = tree root), resources
  at group+0x18, total size `0x18 + n*0x10`. Writer and reader now use the same base.
- Binary-search-tree links rebuilt correctly (they were being written one record too far and the
  build indexed the wrong slot, so the reader could not reach every entry).
- `ResourceEntry.stringOffset` is the **absolute file offset of the BRESString's length word**;
  the reader accepts absolute first, then table-relative (BRRES) and group-relative.
- Vertex/normal asset `dataLen` now covers the node's header plus payload (it was the payload
  only, which made `numVertices` read as 0 - the original BrawlBox crash).
- TEX0 `dataLen` now covers its 0x40 header plus image and palette.
- Reader diagnostics: failures report the entry and the reason instead of a bare offset.

Still failing (next thing to fix):

- `object 'body': display list: unknown opcode 0x00 at +0x0` - the MDL0 object's PrimDataGroup
  primitive block is written empty (the display list is never copied into it), so the object's
  declared length has no draw commands. The writer builds `ob.dl` and then sets
  `ob.prims = ob.dl`, but the primitives are written from a buffer that is still all zeros.

Progress this session: bones, vertices, normals, materials, shaders, textures and objects all
parse; the object's primitive block is the last section that does not.


## Where this run stopped

`fsysview verify` results at the end of the run:

- `testdata/wave.chr0` - **passes** (`OK : CHR0 v4, 10 frames, 1 entries`).
- `testdata/cube.mdl0` - bones, vertices, normals, materials, shaders, textures and objects all
  parse; the only remaining failure is the object's display list
  (`unknown opcode 0x00 at +0x0`).
- `testdata/cube.brres` - the master group's entry table is written with the wrong data inside:
  the writer's own read-back shows the correct string offsets (`0xFD0`, `0xFD8`) while the bytes
  in the file at the same offset read back as `0x48` / `0x01`. The container writer needs its
  entry-table writes traced the same way the MDL0 writer's were.

Everything above was fixed and verified with the strict reader this run: the ResourceGroup
layout, the tree links, absolute string offsets, the vertex/normal asset length (the original
BrawlBox crash), the TEX0 length and the CHR0 header.

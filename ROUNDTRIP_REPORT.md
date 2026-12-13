# BRRES / MDL0 / CHR0 round-trip report

What exists and what the reader says about it, as of this build.

## Shipped and working

- **Exporters**: `src/export/brres.cpp` (container), `mdl0.cpp` (model v9),
  `chr0.cpp` (animation v4). Wired into the CLI (`export …`) and the GUI
  (File ▸ Export …).
- **Rest-pose toggle**: View ▸ “Rest pose (no animation)”, key `P`, and
  `--no-pose` / `--rest-pose` / `--bind-pose` for `render`.
- **Self-test**: `build/Debug/export_selftest.exe` writes
  `testdata/{cube.mdl0, cube.brres, wave.chr0, anims.brres}`.
- **Reader**: `src/export/brres_reader.{h,cpp}` — strict BRRES/MDL0/CHR0 parser
  (magic, version, sizes, alignment, every tree link, every string offset,
  display-list opcodes, bone matrices, texture/shader/object cross-links).
- **Checker**: `build/Debug/verify_export.exe testdata` runs the reader over the
  exported files and prints a field-by-field verdict.

## Where it stands

The reader currently **rejects** all four files, which is the point of the
exercise: it found real bugs in the writers.

| File | Reader verdict |
|---|---|
| `cube.brres` | group table layout still wrong |
| `cube.mdl0` | bone entry string offset does not resolve |
| `wave.chr0` | entry name string does not resolve |
| `anims.brres` | group table layout still wrong |

## Bugs the reader already caught and that are fixed

1. **ResourceGroup header was 0x18, is 0x10** (totalSize, numEntries, first, last).
2. **Master/root sizing**: `ROOTHeader.size` counts the master group; the entry
   table needs one sentinel entry *plus* one per resource.
3. **String offsets in group entries must be absolute** (BrawlLib
   `ResourceEntry.Build()` writes the address itself), not group-relative.
4. **Resource data offsets are relative to the group's entry table**, not the
   file start and not the group header.
5. **MDL0 sections must be 0x10-aligned** (the root Definitions group was not).
6. **BRRES string table entries** are `u32 length + chars`, 4-aligned.

## Remaining work

- Pin the exact sentinel placement in the group table so writer and reader agree.
- Same for MDL0/CHR0 internal groups and their string tables.
- Then: load `cube.brres` in BrawlCrate to confirm the real loader accepts it.

Repo-wide rules: [root AGENTS.md](../AGENTS.md). This file covers only tof/.

# tof/: disc, EXE, archive and format parsers

`tof/` is the Python package for the retail disc image, the PS-X EXE, the archive and asset analysis. Its input is the user's own raw MODE2/2352 `.bin`. Read the module and its focused test for the assigned analysis ([docs/CONTEXT.md](../docs/CONTEXT.md), disc/archive/asset route).

## What is here

| Path | Purpose | Entry command | Focused test |
|---|---|---|---|
| `__init__.py` | Package constants: `REDUMP_MD5`, `SECTOR_RAW`, `SECTOR_USER` | none | none |
| `disc.py` | Read-only access to the raw image and its ISO9660 tree | `py -3.14 -m tof.disc BIN` | `tests/test_disc.py` |
| `edc_ecc.py` | CD-ROM EDC/ECC for Mode 2 XA sectors | library | `tests/test_disc.py` |
| `exe.py` | PS-X EXE parser and static-analysis helpers (`read_exe`, `PsxExe`) | `py -3.14 -m tof.exe BIN OUTDIR` | `tests/test_exe.py` |
| `archive.py` | Disc archive file table and entry reading (`build_manifest`, `read_entry`) | `py -3.14 -m tof.archive BIN OUT_DIR` | `tests/test_archive.py` |
| `scan.py` | First-pass file classifier and embedded-signature scan | `py -3.14 -m tof.scan BIN OUT_DIR` | `tests/test_scan.py` |
| `tim_export.py` | Export structurally valid embedded TIM candidates with provenance | `py -3.14 -m tof.tim_export DISC NEW_OUTPUT_DIRECTORY` | `tests/test_tim_export.py` |
| `formats/` | Format parsers for archive files, one module per format: `character.py` (character model bundles), `character_anim.py` (animations), `character_tex.py` (textures), `mapscript.py` (map event-script disassembler), `mapscript_asm.py` (lossless relocatable source form and assembler), `stage.py` (stage models: room geometry and texture packs), `walkmesh.py` (a stage model's walk mesh: the collision actors move over) | none; `py -3.14 -m tof.formats.mapscript --map 27e`; `--map 27e --source > x.tsrc`; `--assemble x.tsrc -o out.bin` | `tests/test_character.py`, `tests/test_mapscript.py`, `tests/test_stage.py`, `tests/test_walkmesh.py` |

## Rules for editing here

- Layering: `tof/` must not import from `tools/`. `tools/` imports `tof/` (for example `tools/recomp` uses `tof.exe`), so keep these modules free of repo-tool dependencies. Image writing (PNG etc.) belongs in `tools/`.
- Disc access is read-only. Modules take the image path as an argument and must not modify it.
- Outputs go to a caller-supplied directory, normally ignored `out/`. Do not write into `assets/` from here; the layout and naming rules in [assets/README.md](../assets/README.md) apply to whatever promotes assets.
- The archive layout (file table, LBA ranges) is documented in [docs/ARCHIVE.md](../docs/ARCHIVE.md). Check a change against that page and update it if the format understanding changes.
- `tof/` is hashed into the accepted-function cache key ([WORKFLOWS.md](../docs/WORKFLOWS.md#accepted-function-cache)), so a change here makes the next gate run redo the full differential.
- `tools/recomp` imports `tof.exe` (`read_exe`, `PsxExe`, in `ensure.py` and `__main__.py`); `tools/decomp` reaches it through `tools/recomp/ensure.py`. Keep those names and signatures stable, or update the callers and `tests/test_recomp.py` together.
- Classes in `scan.py` are structural guesses with strict checks; do not present them as confirmed formats in docs.
- A format parser documents in its docstring which game function each field was read from, and gets a gate in `tests/` that runs it over every matching disc file.

## Read next

- [docs/ARCHIVE.md](../docs/ARCHIVE.md): archive file table and format notes.
- [docs/ASSET-ROADMAP.md](../docs/ASSET-ROADMAP.md): asset analysis plan.
- [docs/learn/01-cd-sectors.md](../docs/learn/01-cd-sectors.md), [02-psx-exe-and-mips.md](../docs/learn/02-psx-exe-and-mips.md), [04-finding-the-archive.md](../docs/learn/04-finding-the-archive.md): sectors, EXE, archive walkthroughs.

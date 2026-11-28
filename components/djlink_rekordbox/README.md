# Rekordbox parser port

Source: Pajoniiir, commit `5f41df1bfec994e325ec1ccdd4b3ebf4ad88061e`,
`C:\home\Project\Pajoniiir` (read-only reference), imported 2026-10-30.
The donor MIT notice is retained in [LICENSE](LICENSE).

| Local file | Donor file |
|---|---|
| `rekordbox_pdb.c`, `include/rekordbox_pdb.h` | `firmware/p4-core/components/library/rekordbox_pdb.c`, `include/rekordbox_pdb.h` |
| `rekordbox_anlz.c`, `include/rekordbox_anlz.h` | same directory, corresponding ANLZ files |
| `tests/rekordbox/test_pdb.c`, `test_anlz.c` (workspace root) | `tests/rekordbox_pdb/test_pdb.c`, `tests/anlz/test_anlz.c` |

Parser headers, ANLZ source and test sources initially retain donor behavior.
PDB source replaces the USB gate/validation includes and PSRAM allocation calls
with `djlink_rekordbox_platform.h`. This adapter does not implement cancellation,
locking or unmount protection. The existing stdio backend and allocation fallback
remain. No USB/SD/library/UI SDK configuration is copied.

Caller owns the PDB handle and ANLZ heap fields and must close/free them. Calls
are blocking and must not run in ISR, audio render or drawing code. The adapter
now yields one RTOS tick after each bounded PDB backend operation; it still has
no locking or cancellation semantics.

Host builds use donor standalone flags for error/log adapters. Target builds use
ESP error/log types and the private allocation adapter. The first slice compiles
the component without runtime use. The next slice adds the catalog described below.
No files are written by the parsers. Synthetic tests create fixtures only in
`build/host/rekordbox`.

## Boot catalog

`djlink_rekordbox_catalog.c` is Mosaico-specific integration, not donor code.
The read-only storage mount constructs an immutable catalog before audio/GUI
startup. It resolves `/Contents/...` MP3 rows from PDB without recursive scanning,
filters missing/non-regular audio, invalid paths and duplicate/zero track IDs,
and retains a compact PSRAM array. The parser handle is then closed. PDB track
ID is stable only within this mount; persistent identity/generation is not yet
implemented. Candidate-count allocation is retained until reset, including any
unused filtered slots. Runtime catalog rebuild/unmount is unsupported.

The existing storage getters prefer a nonempty catalog and otherwise use the
old shallow MP3 list. Track titles are available to the disposable GUI. ANLZ
base paths are resolved on selection by the MP3 source, which loads DAT/EXT and
requires PPTH to match the audio path. Validated PVBR geometry is used for Seek
and the existing new Hot Cue cache; the user confirmed their basic device
operation and subjective performance improvement. The user also confirmed
recognition and correct-position playback of exported Hot Cues. P5-B is closed
with basic acceptance; exhaustive timing, stress and format qualification remain.
The point selector exposes only single performance cues in their original A–H
slots; memory cues, loops, invalid and duplicate slots are excluded. The audio
adapter converts timestamps and preloads the existing PCM bank on selection.
SET/CLEAR remain RAM-only; the export is never rewritten.
The path resolver preserves UTF-8 bytes and rejects traversal/ambiguous segments.
It requires separate non-overlapping input/output buffers. Host tests validate
Unicode path bytes; actual FatFS non-ASCII access remains a device test.

The S31 build uses `SPIRAM_USE_CAPS_ALLOC`, not automatic PSRAM-backed malloc.
All large PDB arrays, including the mandatory 1024-track array and temporary
name tables, therefore use the PSRAM-priority allocation helper. Small handles
remain on the ordinary heap. This is a port difference from the donor. Catalog
failures log their phase/result or requested allocation size instead of only
silently falling back to the shallow list.

ANLZ port differences: metadata transaction scratch and cue merge scratch now
use heap storage instead of large task-stack objects. Beats, waveforms, color
preview and clone buffers use the PSRAM-priority helper, with ordinary heap as
fallback. Reads cooperate on a 4 ms processing budget (large reads split at
1024 bytes); this is not a bound on blocking filesystem latency. The parser's
transactional DAT/EXT publication and ownership contracts are retained.

# Saving a project

Cubase Pro 16.0.5.174, arm64, static analysis. Used by `save_project` (`P::saveProject`, `source/save_plan.h`).
Addresses are static ones of that build; at run time everything is found by code (`docs/robustness.md`).

## The path of File > Save
`GApplication`'s command handler (0x102c10894, slot 23) handles File / Save, Save As, Save New Version and Revert:

1. `document = app->activeDocument ()` (slot 57; `PSequencerApplication` 0x101810698). The application object is the
   global 0x104b593d0.
2. A document without a path, or Save As: a file dialog, then `document->setPath (FNPath*)` (slot 28), which keeps its
   own reference and updates the window titles. Null is allowed (pool 0x100d732b4 and window 0x102f0fa80 both check
   for it), so a failed first save can be taken back.
3. `app->saveDocument (document, null)` (slot 58; 0x101813118, the work is in 0x101810ea8) -> bool. If it fails, the
   handler puts the old path back.

`writeProject` (0x101810ea8) writes to a temporary file when the target exists and swaps the two afterwards. It opens
message boxes when the file was written by another program version, when the 2 GB limit is hit, and when writing fails.
A box blocks Cubase until somebody answers it, so `save_project` checks what it can beforehand: folder, write access,
free space, and the version.

- **Version question:** `document + 0x100` holds the `PAppVersion` of the file, null for a file this version wrote. The
  box appears unless `PAppVersion::isSame (that, programName (app), programVersion (app))`.
- **Open dialogs:** File > Save is off while `UDesktop` (global 0x104b5a678) slot 120 says that a modal dialog is open.
- **Unsaved changes:** `PArrangement::isModified (document, false)` (0x101752e64) only reads. With `true` it ignores
  what the last automatic backup already covers.

## A copy that leaves the project alone
The automatic backup (0x101810cdc) calls the same `saveDocument` with the backup's `FNPath` as the second argument, with
bit 1 of the global flags 0x104b4bb74 set. The project keeps its path. If it had unsaved changes it still has them
(bit 0 of `document + 0x144`), and the recent files do not change. `save_project` with `copy: true` does the same.

- The flag is put back after a fault inside the save too: the guard jumps past destructors, so the next call does it.
- A save to a file that does not exist clears `document + 0x100`. For a copy that would silence the version question of
  the next real save, so the field is taken out during the copy and put back.
- Copies are written only next to the project. References to audio files were not checked for another folder.

## Not used
- The command File / Save (`run_command`): it acts on the window in front and can open the file dialog.
- `ServiceAction` / `SaveDocument` (application slot 47): its base implementation is the only one and was not needed.

## Windows x64

Cubase Pro 16.0.10.208 uses the same save sequence. The Windows profile in
`source/windows_host.cpp` checks the executable and the concrete virtual methods.
The command handler at RVA `0x36d2b80` reads the active document at slot 56,
sets its path at slot 27 and saves at application slot 57. The modal check uses
desktop slot 117. The backup routine at RVA `0x1d39da0` checks the modified state
and brackets the same save call with bit 1 of the save flags. The version check
in the writer at RVA `0x1d580d0` uses the document's version at offset `0x100`.
The active document's project at `0x108` must match the track owner.

The Windows adapter checks the relative jump at offset `0xaf` in the slot 57
implementation against the mapped writer before changing the document. This
also makes the writer visible in diagnostics. Saving still goes through Cubase's
document method.

The host allocates the reference-counted path. The file name and folder are
UTF-16 strings. The shared save routine checks the reconstructed native path
before changing the document and verifies the written container after saving.

# runtime/sdk

(Phase 3, 4, 5a, 5a2) The console's system services, answered at the IPC boundary
(`docs/decisions/0004-services-at-the-ipc-boundary.md`), and the few SDK functions replaced by name.
Reference: `docs/dev/reference/services.md`, `input.md`, `vi.md`, `audio.md`, `fonts.md`.

| Folder | Files |
|---|---|
| `ipc/` | `ipc.c/.h`: HIPC messages, CMIF and TIPC, sessions and domains, control requests, the service registry, the report of every service and command reached |
| `services/` | `services.c/.h` (the registry by name, services opened without commands yet), one file per service: `sm.c`, `lm.c`, `applet.c` (appletOE and the AM interfaces), `applet_storage.c` (IStorage, IStorageAccessor), `account.c` (acc:u0, IProfile) with `account_store.c` (the user kept on the host), `aoc.c` (aoc:u), `system_settings.c` (the system language), `pctl.c`, `time.c` (time:u and its shared memory), `fsp_srv.c` (the RomFS storage, OpenSaveDataFileSystem), `fsp_fs.c` (IFileSystem, IFile, IDirectory over a save), `ldr_ro.c` (the NRO capture or mapping) with `ro_checks.c/.h` (ro's checks of an NRR and an NRO), `hid.c` (IHidServer, IAppletResource, IActiveVibrationDeviceList; the shared memory is `runtime/input/`), `friends.c` (friend:u); (phase 5a2) `aud.c` (aud:u and the renderer, device and manager interfaces, forwarded) with `aud_server.c/.h` (the SDK's own renderer server on a thread of the system process), `auddmg.c` (auddmg:u), `pl.c` (pl:u) with `pl_fonts.c/.h` (the built-in fonts' shared memory, made from the project's own font set) and `pl_buttons.c/.h` (the button font's glyphs set for player 1's controller family at the start) |
| `fs/` | `blob.h`, `blob_file.c`, `blob_zidx.c`: readers of host bytes at any offset, a file range or a zstd frame through its block index (`fs.md#blob-readers`, `archive-42.md`); `romfs.c/.h`: the RomFS image served from the map `tools/prepare/romfs.py` writes (`fs.md#the-romfs-image`); `save_store.c/.h`: saves as host folders with a commit journal, `host_tree.c/.h`: copying and removing folder trees (`saves.md`); `fs_results.h`: nn::fs results |
| `override/` | (phase 5a) SDK functions replaced by name (`docs/dev/reference/loader.md#sdk-overrides`): `ov_nv.c` (`nv::` graphics allocator and start), `ov_vi.c` (`nn::vi` display, layers, native windows), `overrides.c/.h` (their tables, added to the registry by the composition root) |

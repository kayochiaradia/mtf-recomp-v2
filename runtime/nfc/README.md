# runtime/nfc

(Phase 10.) The NFC readers' tag source and the amiibo data behind it; `docs/dev/reference/amiibo.md`. `nfp:user`
(`runtime/sdk/services/nfp.c`) is the only client in the runtime; a menu or a launcher will call `nfc.h`'s functions.
Layer: beside `input` and `sdk`, above `core` and `platform`; it includes neither.

| File | Contents |
|---|---|
| `nfc.h`, `nfc.c` | The tag source interface (`NfcSource`: nothing presented, the default; the virtual amiibo), presenting and removing a tag, listing the amiibo folder, the listeners, and the development trigger (the option `amiibo` and `<amiibo-dir>/present.txt`, read while a device searches). Lock order: the notify lock, then a listener's locks, then the module's own; no listener runs under the module's lock. |
| `amiibo_dump.h`, `amiibo_dump.c` | An NTAG215 dump of 532, 540 or 572 bytes: only the UID and the model block, the parts stored in the clear; nothing is decrypted. |
| `amiibo_record.h`, `amiibo_record.c` | The runtime's own record per figure in `<save-dir>/amiibo/<uid>.rec`: owner settings, write counter, application area; written whole and atomically, refused when damaged. |

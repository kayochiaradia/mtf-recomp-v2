# runtime/video

(Phase 5a3.) The game's movies (`docs/decisions/0009-movies-at-codec-api.md`): `nn::codec`'s video API answered by
name, its decoder service on the host, the pictures decoded through the `VideoDecoder` seam. References:
`docs/dev/reference/movies.md` (the client, the decoder service, events, image pools, sync handles),
`docs/dev/reference/video-decoder.md` (the seam and libvpx); the game's use: `docs/dev/game/movies.md`.

Layer: beside `sdk` (`ARCHITECTURE.md` section 3). The composition root registers the overrides (`video_register`),
points the pools' write hook at the graphics front end (`vpool_set_write_hook(nvn_host_wrote)`) and asks for the
report at exit; nothing here includes `gfx/`.

| File | Contents |
|---|---|
| `video.c/.h` | The area's registration (every override table below) and its exit report |
| `ov_codec.c` | `nn::codec`'s decoders by name: VP9's 9 entry points on the host, kept to the SDK's layout of `Vp9DecoderType` so its lifted `Acquire…OutputBuffer` and `Get…SubmissionReadyEvent` run as they are; VP8, H.264 and AV1 (9 each) are traps that name themselves; `nn::codec::video::Initialize` / `Finalize` |
| `ov_pool.c` | The decoder image pools by name: the buffer's size, the pool, `ReadDecoderOutputImageNv12` / `Rgba`, finalize |
| `ov_syncpt.c` | `nn::syncpt::sdk`'s sync point events and `nn::gs::TryWaitNativeSync` by name |
| `decoder.c/.h` | The decoder service: packets, one host thread per decoder holding no virtual core, output buffers in the order the game gives them, the submission-ready event, results 3603 / 3604 |
| `image_pool.c/.h` | The pools' table, the pictures' storage in the game's buffer (pitch-linear), the reads, the write hook |
| `native_sync.c/.h` | The 16-byte native sync handles and the sync point events armed on them |
| `guest_os.c/.h` | The SDK's own `nn::os` functions the overrides call on guest objects (bind a host event to a `SystemEventType`, MultiWait holders) |
| `video_decoder.h` | `VideoDecoder`, the Video decoder seam (`ARCHITECTURE.md` section 4) |
| `vdec_vpx.c` | libvpx (VP9, 8-bit 4:2:0): 4 threads (2 under 8 CPUs) and row threading; built by `tools/build/deps.py` |
| `vdec_script.c` | A scripted decoder for the self-tests (each packet says what it shows); the codec names and the thread rule |

Self-tests: `runtime/tests/test_video.c` (`video-*`, both variants; `docs/dev/reference/movies.md#how-to-test-it`).

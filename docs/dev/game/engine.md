# The game's code: modules, libraries and engine

What Mario Tennis Fever 1.1.1's binaries are made of, read from their symbols and from the boot (facts only; tools and
dates below). Where the boot reaches is in `boot.md`.

## The three modules

| Module | What it is | Size | Functions (lifted) |
|---|---|---|---|
| `main` (ExeFS) | the boot stub: unpacks the game's NRO and hands it to `nn::ro`; also holds the C allocator (`malloc`, `free`) and the Geomerics Enlighten middleware (`Enlighten::`, `Geo::`) that the NRO imports | 156,576 instructions | 1,590 |
| `sdk` (ExeFS) | Nintendo's SDK (20.5.17): system libraries, the C and C++ runtime, NVN's entry point | 2,021,700 instructions | 47,908 |
| the NRO (`nro0`, RomFS archive `42` -> unpacked at run time) | the game itself | 24,764,416 bytes, 4,954,112 instructions | 60,959 |

The NRO exports one name, `Abort_()` (`_Z6Abort_v`, 20 bytes), which `main` imports and calls after `nn::ro::LoadModule`:
it is the game's entry. Its build id is `250a510a934129cb38e930c9a29082b697fd76c4`.

## What the NRO imports

1,203 names: 1,102 defined by `sdk`, 88 by `main`, 14 by neither. The 14 are weak (`STB_WEAK`), so the console's loader
leaves them unresolved and the game checks them: 8 of the offline shader compiler (`glslcInitialize`, `glslcCompile`,
`glslcCompileSpecialized`, `glslcCompilePreSpecialized`, `glslcFinalize`, `glslcGetVersion`, `glslcSetAllocator`,
`glslcGetDefaultOptions`), 2 thread-local wrappers of gRPC (`grpc_core::ExecCtx::exec_ctx_`,
`ApplicationCallbackExecCtx::callback_exec_ctx_`), 4 zstd trace hooks of `nn::pia`.

By library (the first namespace; C names together):

| Library | Names | Library | Names |
|---|---|---|---|
| C library and other C | 254 | `nn::ldn` (local wireless) | 26 |
| `nn::audio` | 151 | `Geo::` (Enlighten's base, from `main`) | 25 |
| other C++ (`operator new`, the C++ runtime, ...) | 115 | `nn::fs` | 24 |
| `nn::os` | 93 | `nn::fontll` | 24 |
| `nn::hid` | 55 | `nn::streamplay` | 23 |
| `nn::util` | 45 | `nn::oe` | 22 |
| `nn::async` | 44 | `nn::friends` | 22 |
| `movie::` | 39 | `nn::account` | 19 |
| `nn::movie` | 34 | `nn::prepo` | 17 |
| `nn::socket` | 31 | `nn::time` | 16 |
| `nn::nfp` (amiibo) | 26 | `nn::err` | 12 |

and fewer than 12 each: `nn::mem` 10, `nn::nifm` 9, `nn::crypto` 9, `nn::vi` 8, `nn::ssl` 8, `nn::lmem` 6, `nn::image`
6, `nn::swkbd` 5, `nn::diag` 4, `nn::pl` 4, `nn::pia` 4, `Enlighten::` 3, `nn::ngc` 2, `nv::` 2, `nn::nsd` 2, `nn::ro`
1, `nn::detail` 1, and NVN's C entry points, 2: `nvnBootstrapLoader` (every other NVN function is reached through the
procedure addresses it returns) and `nvnPrivate0`. Both are defined by `sdk`.

## The graphics path, as far as the boot reaches

The game sets the graphics allocator (`nv::SetGraphicsAllocator`, `nn::gs::sdk::InitializeGraphicsAllocator`), calls
`nv::InitializeGraphics`, asks `nn::gs::sdk::CanBootWithRemoteMemory`, and boots the graphics system:
`nn::gs::sdk::BootGraphicsSystem` -> `nn::gsv::BootWithRemoteMemory` -> `nn::am::GetGraphicsSupervisor` (appletOE
`ISelfController` 2000, a TIPC session to the Switch 2's GraphicsSupervisor). Before phase 5a the boot stopped there.
The sdk's other exported names of this path (not reached; order unknown): `nn::gsv::GetUserSession`,
`GetGraphicsResourceUserId`, `TryGetBuiltinDonateMemory`, `nn::nvsrv::BootWithRemoteMemory`,
`nn::gpu::sdk::BootWithRemoteMemory`, `nn::gs::sdk::BootNativeMemoryManagement`, and the native window
(`nn::gs::sdk::ConnectNativeWindow`, `CreateNativeWindowBuffer`, `AcquireNativeWindowBuffer`,
`PresentNativeWindowBuffer`, `SetNativeWindowColorSpace`).

Since phase 5a `nv::` and `nn::vi` are SDK overrides and the runtime is the NVN2 driver (decision 0007), so none of
those is reached: the game goes on to `nvnBootstrapLoader`, its device, a `vi` layer, the window, pools, command
buffers and its queue, then to `hid`, `friend:u` and `aud:u`, where the boot stops (`boot.md#graphics-and-input`).
What it asked of NVN: `rendering.md`.

## Threads

Before the stop the game creates 25 threads besides the main thread (`boot.md`): the boot stub's 6 unpackers (priority
47, one per core 0-5) and one AM thread before the NRO; after it 6 of priority 42 (cores 0-2, twice each), 2 of 43, 2 of
29, 2 of 34 and 6 of 44 (core 0). What each runs is not known yet (all start at the SDK's thread entry, `sdk+0x150760`).

## How this was measured

- Imports and exports: `recomp/executable.py` on `build/game/1.1.1/nro/<sha256>.nro`, `exefs/sdk` and `exefs/main`,
  names demangled with llvm-mingw's `llvm-cxxfilt`; grouped by the first `nn::` namespace (2026-12-07).
- Instructions and functions: `recomp/gen.py` (`build.md#measurements`).
- The graphics path and threads: the boot's log and `fnprof` profile (`boot.md`).

## Known problems

- The SDK version (20.5.17) is the plan's reading, not re-measured here.
- The meaning of the game's threads and of most NRO functions (no symbols but `Abort_()`) is not known.

"""Fetches the runtime's third-party libraries at pinned versions and builds them with the project's clang for the
build's CPU level: libvpx (the VP9 decoder that stands in for the console's hardware decoder, decision 0009) and the
Khronos Vulkan headers (header-only: the Vulkan back end loads the system's Vulkan loader at run time,
runtime/gfx/vk/vk_load.c), SDL3 (its headers; on Windows its library, built from SDL's source with libusb loaded at
run time, and libusb's own DLL), RenHDrum, and stb_truetype and stb_image (the settings menu's text, its golden test).

Why: the movies are VP9 (measured: all 164, tools/survey/movies.py), decoded on the PC below `nn::codec`'s API. The
library is built from its release source with the same compiler and CPU flags as the runtime (x86-64-v3,
tools/cpu/toolchain.py MARCH), so it is reproducible from a pinned, hash-checked archive; nothing prebuilt by a third
party is linked. libvpx picks its SIMD paths at run time (its RTCD), so it also carries the paths of newer CPUs
(AVX-512), called only when CPUID has them.

How: `configure` (libvpx's own, run with bash) writes the configuration; the source list is read from libvpx's `.mk`
files by a small evaluator of the make subset they use (`+=`, `:=`, `ifeq`/`ifneq`/`else`/`endif`, `$(filter)`,
`$(filter-out)`, `$(or)`), as libvpx's `libs.mk` assembles it; `build/make/rtcd.pl` (perl) writes the dispatch
headers; clang compiles (the per-file SIMD flags of libvpx's Makefile: `_sse2.c` -> -msse2 ...), nasm assembles the
`.asm` files, llvm-ar archives. SDL3 is built by its own CMake (build_sdl3): the official MinGW release's arguments
plus libusb, with the project's clang. A build is kept while its stamp (pins, clang, flags, this script) is unchanged.

Windows needs nothing installed: nasm is fetched too (a build tool, not linked), CMake and Ninja are the project's
dev tools (pyproject.toml, from PyPI). Linux builds the same way when nasm
is on PATH; without it the build says so and uses the distribution's libvpx (pkg-config `vpx`, e.g. Ubuntu's
libvpx-dev) instead.

Output: build/deps/<target>-avx2/include/vpx/*.h, lib/libvpx.a, stamp.json (avx2: tools/cpu/toolchain.py BUILD);
build/deps/windows-sdl3/SDL3.dll and its stamp.json; the Vulkan headers in
build/deps/src/Vulkan-Headers-<version>/include (the same for every target); sources in build/deps/src,
archives in build/deps/dl. doc: docs/dev/reference/build.md#third-party-libraries

Usage: uv run python tools/build/deps.py [--target windows|linux] [--jobs N] [--force]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEPS = ROOT / 'build' / 'deps'
sys.path.insert(0, str(ROOT / 'tools' / 'cpu'))
from toolchain import BUILD, MARCH, NO_CLANG, find_clang  # noqa: E402


@dataclass(frozen=True)
class Pin:
    name: str
    version: str
    url: str
    sha256: str
    folder: str   # the folder the archive unpacks to
    licence: str


LIBVPX = Pin('libvpx', '1.17.0', 'https://github.com/webmproject/libvpx/archive/refs/tags/v1.17.0.tar.gz',
             '1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a', 'libvpx-1.17.0', 'BSD-3-Clause')
# Vulkan-Headers: vulkan/*.h and vk_video/*.h only (no library). The hash was checked against mkw-recomp's own pin of
# the same tag (tools/build/sysroot.py @ 6de36c19).
VULKAN_HEADERS = Pin('Vulkan-Headers', '1.4.368',
                     'https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.368.tar.gz',
                     '5c5c6f64fcce28a24cc934143a048707af036a858e4ed11d7f71fe016006ecda', 'Vulkan-Headers-1.4.368',
                     'Apache-2.0 OR MIT')
NASM_WIN64 = Pin('nasm', '2.16.03', 'https://www.nasm.us/pub/nasm/releasebuilds/2.16.03/win64/nasm-2.16.03-win64.zip',
                 '3ee4782247bcb874378d02f7eab4e294a84d3d15f3f6ee2de2f47a46aa7226e6', 'nasm-2.16.03', 'BSD-2-Clause')
# SDL3 (phase 9, the controllers: its gamepad layer and HIDAPI drivers): the release's source, for its headers (both
# targets compile against them) and, on Windows, for SDL3.dll built here (build_sdl3), copied beside the executables
# and opened at run time (runtime/input/pad_sdl.c); on Linux the distribution's libSDL3.so.0 is opened instead. Built
# here because SDL's driver for the Switch 2 controllers exists only in a build with libusb
# (src/joystick/hidapi/SDL_hidapijoystick_c.h), which the official SDL3.dll is not. The hash is the one GitHub's
# release page lists for the asset.
SDL3 = Pin('SDL3', '3.4.22', 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz',
           '60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427', 'SDL3-3.4.22', 'Zlib')
# The official MinGW release's CMake arguments (SDL's build-scripts/release-info.json, "mingw"), without its test
# library, plus libusb loaded by SDL at run time (SDL_HIDAPI_LIBUSB_SHARED): SDL3.dll does not import libusb, it opens
# libusb-1.0.dll when its HIDAPI layer starts and goes on without it when the file is missing.
SDL3_CMAKE = ['-DSDL_SHARED=ON', '-DSDL_STATIC=OFF', '-DSDL_DISABLE_INSTALL_DOCS=ON', '-DSDL_RELOCATABLE=ON',
              '-DSDL_TEST_LIBRARY=OFF', '-DSDL_TESTS=OFF', '-DSDL_VENDOR_INFO=mtf-recomp-v2', '-DSDL_HIDAPI_LIBUSB=ON',
              '-DSDL_HIDAPI_LIBUSB_SHARED=ON', '-DCMAKE_BUILD_TYPE=Release']
# libusb (Windows only, SDL's Switch 2 driver talks to the controller through it): the official release's MinGW64
# libusb-1.0.dll, unmodified, copied beside SDL3.dll with its licence and the release's source (LGPL-2.1, which asks
# that the source go with the library). Nothing of libusb is compiled into the project's code; SDL3.dll is built
# against libusb.h (data layouts, constants and small inline helpers: LGPL-2.1 section 5) and its import library,
# which only names the DLL. Hashes: the release page's.
LIBUSB_WIN = Pin('libusb', '1.0.29', 'https://github.com/libusb/libusb/releases/download/v1.0.29/libusb-1.0.29.7z',
                 '964a38152ca9a104cd00ec8d2f0617b89cd814f9b635e29763c68563d951521d', 'libusb-1.0.29-windows',
                 'LGPL-2.1-or-later')
LIBUSB_SRC = Pin('libusb-src', '1.0.29',
                 'https://github.com/libusb/libusb/releases/download/v1.0.29/libusb-1.0.29.tar.bz2',
                 '5977fc950f8d1395ccea9bd48c06b3f808fd3c2c961b44b0c2e6e29fc3a70a85', 'libusb-1.0.29',
                 'LGPL-2.1-or-later')
# RenHDrum (phase 9, HD rumble): the release's source (its recomp C bridge, compiled into the Windows executables,
# and its header) and its Windows library, opened at run time by the bridge from beside the executable. The tag
# archive's hash was measured at its first download (tag v0.9.1 = commit 6a80e889); the library's is the release
# page's.
RENHDRUM_SRC = Pin('RenHDrum', '0.9.1', 'https://github.com/trzz1214/RenHDrum/archive/refs/tags/v0.9.1.tar.gz',
                   '9945eef80a6de4dfda27a780dd64c6a4ec93ad18e1f67cb0a047d3070896b93f', 'RenHDrum-0.9.1',
                   'MIT OR Apache-2.0')
RENHDRUM_DLL = Pin('renhdrum.dll', '0.9.1',
                   'https://github.com/trzz1214/RenHDrum/releases/download/v0.9.1/renhdrum.dll',
                   '4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc', '', 'MIT OR Apache-2.0')
# stb_truetype (the settings menu's text, runtime/ui/ui_font.c): one header at a fixed commit of nothings/stb, its
# implementation compiled once (runtime/ui/ui_stb.c). Single file (folder ''); the hash measured at the first download.
STB_TRUETYPE = Pin('stb_truetype.h', '1.26', 'https://raw.githubusercontent.com/nothings/stb/'
                   'f58f558c120e9b32c217290b80bad1a0729fbb2c/stb_truetype.h',
                   'ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab', '', 'MIT OR Unlicense')
# stb_image (the settings menu's golden-image self-test reads its PNG; PNG only), the same commit.
STB_IMAGE = Pin('stb_image.h', '2.30', 'https://raw.githubusercontent.com/nothings/stb/'
                'f58f558c120e9b32c217290b80bad1a0729fbb2c/stb_image.h',
                '594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3', '', 'MIT OR Unlicense')
# The sources of the project's own font set (tools/fonts/build_fonts.py, decision 0011): Noto Sans 2.015 and Noto
# Sans Math, Symbols and Symbols 2 (unhinted TrueType, from the Noto project's release site at a fixed commit) and the
# regional subsets of Noto Sans CJK 2.004 (OpenType/CFF, from noto-cjk at a fixed commit), with their licence texts.
# Single files (folder ''); hashes measured at the first download.
_NOTO = 'https://raw.githubusercontent.com/notofonts/notofonts.github.io/28b15b4b43b7bed62b5cf6e6b0b5ff5846270535/fonts/'
_CJK = 'https://raw.githubusercontent.com/notofonts/noto-cjk/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/'
_ATKINSON = ('https://raw.githubusercontent.com/googlefonts/atkinson-hyperlegible-next/'
             '7925f50f649b3813257faf2f4c0b381011f434f1/')
_ENCODE = ('https://raw.githubusercontent.com/google/fonts/3908f69bac3b1e31786bf9c9af2f7935ca48cd74/ofl/encodesans/')
FONT_PINS = (
    Pin('NotoSans-Regular.ttf', '2.015', _NOTO + 'NotoSans/unhinted/ttf/NotoSans-Regular.ttf',
        'f3961a9cde016d41a4879aecda1474d3a36d6bf54fa0e4643de029cc2248b0e8', '', 'OFL-1.1'),
    Pin('NotoSans-SemiCondensed.ttf', '2.015', _NOTO + 'NotoSans/unhinted/ttf/NotoSans-SemiCondensed.ttf',
        '502ac6468c79fb85d181cff3048a9fc8a6f46213e74187c4b13ee74c01bc40a6', '', 'OFL-1.1'),
    Pin('NotoSansMath-Regular.ttf', '3.000', _NOTO + 'NotoSansMath/unhinted/ttf/NotoSansMath-Regular.ttf',
        'b127e84699212b6b2ef50aff58e0ebebeec04ffe6db1b9eb9e209c8c3d97b4aa', '', 'OFL-1.1'),
    Pin('NotoSansSymbols-Regular.ttf', '2.003', _NOTO + 'NotoSansSymbols/unhinted/ttf/NotoSansSymbols-Regular.ttf',
        '6eea9cb4cd39269ea9f95ba5c2735f80ae74049dfc9e1a7c932a5cfc8f0c3030', '', 'OFL-1.1'),
    Pin('NotoSansSymbols2-Regular.ttf', '2.008', _NOTO + 'NotoSansSymbols2/unhinted/ttf/NotoSansSymbols2-Regular.ttf',
        'c4a0a80f0041ce4be81e2478faad22776d23edb98ae3f0d19bd37044820ecf9d', '', 'OFL-1.1'),
    Pin('NotoSansJP-Regular.otf', '2.004', _CJK + 'SubsetOTF/JP/NotoSansJP-Regular.otf',
        'dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073', '', 'OFL-1.1'),
    Pin('NotoSansSC-Regular.otf', '2.004', _CJK + 'SubsetOTF/SC/NotoSansSC-Regular.otf',
        'faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9', '', 'OFL-1.1'),
    Pin('NotoSansTC-Regular.otf', '2.004', _CJK + 'SubsetOTF/TC/NotoSansTC-Regular.otf',
        '5bab0cb3c1cf89dde07c4a95a4054b195afbcfe784d69d75c340780712237537', '', 'OFL-1.1'),
    Pin('NotoSansKR-Regular.otf', '2.004', _CJK + 'SubsetOTF/KR/NotoSansKR-Regular.otf',
        '69975a0ac8472717870aefeab0a4d52739308d90856b9955313b2ad5e0148d68', '', 'OFL-1.1'),
    Pin('Noto Sans OFL.txt', 'ffaec0a7', 'https://raw.githubusercontent.com/notofonts/latin-greek-cyrillic/'
        'ffaec0a756877220dbf718ce08b8479a0be82479/OFL.txt',
        'cee9892f9f0cc8fe882c9e9537ee6a89621d86ee7ceaf70b02e2b2b1c25c061a', '', 'OFL-1.1'),
    Pin('Noto Sans CJK LICENSE', 'f8d15753', _CJK + 'LICENSE',
        '6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2', '', 'OFL-1.1'),
    # the settings menu's own faces (docs/dev/reference/fonts.md#the-menus-faces)
    Pin('AtkinsonHyperlegibleNext-Regular.ttf', '2.001', _ATKINSON + 'fonts/ttf/AtkinsonHyperlegibleNext-Regular.ttf',
        '88ed5c31a71584c7772963b02d04bef1eb7e3d2e9c8b9cb204339b1f82cf432c', '', 'OFL-1.1'),
    Pin('AtkinsonHyperlegibleNext-Bold.ttf', '2.001', _ATKINSON + 'fonts/ttf/AtkinsonHyperlegibleNext-Bold.ttf',
        '994414047df66bb4998d01c1cb1eeb4a2ddc4622d1aa56bbb8adbeca7645b041', '', 'OFL-1.1'),
    Pin('Atkinson Hyperlegible Next OFL.txt', '7925f50f', _ATKINSON + 'OFL.txt',
        'aca6a428580965d2297d1b718042dd427c2a9443ece3b0d02d758e161e0c4030', '', 'OFL-1.1'),
    Pin('EncodeSans-variable.ttf', '3908f69b', _ENCODE + 'EncodeSans%5Bwdth,wght%5D.ttf',
        '7735320abb63a1022d086c938872dae32754db733ecd4dcd402f2a445cbeb43f', '', 'OFL-1.1'),
    Pin('Encode Sans OFL.txt', '3908f69b', _ENCODE + 'OFL.txt',
        'b47f4d635e8c592a37e98f751627cad0a81694c56aecc603b33819a908ea9625', '', 'OFL-1.1'),
)

# The decoder only: VP9 decoding, 8-bit (every movie is profile 0), threads, the CPU's SIMD found at run time; no
# encoder, VP8, post-processing (the console's decoder does none), tools, tests or WebM I/O (the SDK demuxes).
CONFIGURE = ['--enable-runtime-cpu-detect', '--disable-vp8', '--disable-vp9-encoder', '--enable-vp9-decoder',
             '--disable-vp9-highbitdepth', '--disable-postproc', '--disable-vp9-postproc', '--enable-multithread',
             '--disable-examples', '--disable-tools', '--disable-docs', '--disable-unit-tests', '--disable-webm-io',
             '--disable-libyuv', '--as=nasm']
TARGETS = {'windows': 'x86_64-win64-gcc', 'linux': 'x86_64-linux-gcc'}
# libvpx's libs.mk: the source groups of a VP9-decoder build and the folder each is listed relative to
GROUPS = (('vpx/vpx_codec.mk', 'API_SRCS', 'vpx/'), ('vpx_mem/vpx_mem.mk', 'MEM_SRCS', 'vpx_mem/'),
          ('vpx_scale/vpx_scale.mk', 'SCALE_SRCS', 'vpx_scale/'),
          ('vpx_ports/vpx_ports.mk', 'PORTS_SRCS', 'vpx_ports/'),
          ('vpx_dsp/vpx_dsp.mk', 'DSP_SRCS', 'vpx_dsp/'), ('vpx_util/vpx_util.mk', 'UTIL_SRCS', 'vpx_util/'),
          ('vp9/vp9_common.mk', None, None), ('vp9/vp9dx.mk', 'VP9_DX_SRCS', 'vp9/'))
# assembled only as includes of other files (libs.mk ASM_INCLUDES)
ASM_INCLUDES = {'third_party/x86inc/x86inc.asm', 'vpx_ports/x86_abi_support.asm',
                'vpx_dsp/x86/bitdepth_conversion_sse2.asm'}
RTCD = (('vp9_rtcd', 'vp9/common/vp9_rtcd_defs.pl'), ('vpx_dsp_rtcd', 'vpx_dsp/vpx_dsp_rtcd_defs.pl'),
        ('vpx_scale_rtcd', 'vpx_scale/vpx_scale_rtcd.pl'))
SIMD_FLAGS = (('_sse2.c', ['-msse2']), ('_sse3.c', ['-msse3']), ('_ssse3.c', ['-mssse3']), ('_sse4.c', ['-msse4.1']),
              ('_avx.c', ['-mavx']), ('_avx2.c', ['-mavx2']),
              ('_avx512.c', ['-mavx512f', '-mavx512cd', '-mavx512bw', '-mavx512dq', '-mavx512vl']))
# Third-party code keeps its own warnings to itself (-w): the gate's no-warning rule is for our code.
CFLAGS = ['-O3', '-DNDEBUG', '-fno-common', '-std=gnu11', '-w']


class DepsError(RuntimeError):
    pass


# ---- fetching

def download(pin: Pin) -> Path:
    """The pin's file downloaded (once) into build/deps/dl and checked against its hash."""
    dl = DEPS / 'dl' / pin.url.rsplit('/', 1)[-1]
    if '/archive/refs/tags/' in pin.url:   # GitHub tag archives are named after the tag alone
        dl = DEPS / 'dl' / f'{pin.name}-{pin.version}.tar.gz'
    elif dl.name in ('OFL.txt', 'LICENSE'):   # several projects' licences have these names: each its own file
        dl = DEPS / 'dl' / pin.name
    if not dl.is_file() or _sha256(dl) != pin.sha256:
        dl.parent.mkdir(parents=True, exist_ok=True)
        print(f'deps: fetching {pin.name} {pin.version} from {pin.url}', flush=True)
        tmp = dl.with_suffix(dl.suffix + '.part')
        try:
            with urllib.request.urlopen(pin.url, timeout=120) as r, tmp.open('wb') as f:
                shutil.copyfileobj(r, f)
        except OSError as e:
            raise DepsError(f'cannot download {pin.url}: {e} (put the file at {dl} by hand)') from e
        got = _sha256(tmp)
        if got != pin.sha256:
            tmp.unlink()
            raise DepsError(f'{pin.url}: SHA-256 {got}, the pin says {pin.sha256}: not used')
        tmp.replace(dl)
    return dl


def fetch(pin: Pin, into: Path) -> Path:
    """The pin's archive downloaded (once) and checked, unpacked under `into`; returns the unpacked folder."""
    dl = download(pin)
    out = into / pin.folder
    mark = out / '.mtf-unpacked'
    if not mark.is_file() or mark.read_text(encoding='utf-8') != pin.sha256:
        if out.exists():
            shutil.rmtree(out)
        into.mkdir(parents=True, exist_ok=True)
        if dl.name.endswith('.7z'):   # no top folder inside; Windows' own tar (libarchive) reads 7-Zip
            out.mkdir(parents=True)
            tar = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32' / 'tar.exe'
            if not tar.is_file():
                raise DepsError(f'{dl.name}: Windows\' tar.exe (it reads 7-Zip archives) is not at {tar}')
            _run([str(tar), '-xf', str(dl), '-C', str(out)], out)
        elif dl.name.endswith('.zip'):
            with zipfile.ZipFile(dl) as z:
                z.extractall(into)
        else:
            with tarfile.open(dl) as t:
                t.extractall(into, filter='data')
        if not out.is_dir():
            raise DepsError(f'{dl.name} did not unpack to {pin.folder}')
        mark.write_text(pin.sha256, encoding='utf-8')
    return out


def _sha256(p: Path) -> str:
    with p.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


# ---- the make subset of libvpx's .mk files

class MakeVars:
    """Variables of a make file subset: simple and appending assignments, conditionals, a few functions."""

    def __init__(self, initial: dict[str, str]):
        self.v = dict(initial)

    def expand(self, s: str) -> str:
        out, i = [], 0
        while i < len(s):
            if s.startswith('$(', i):
                depth, j = 1, i + 2
                while j < len(s) and depth:
                    depth += {'(': 1, ')': -1}.get(s[j], 0)
                    j += 1
                if depth:
                    raise DepsError(f'unbalanced $( in {s!r}')
                out.append(self._call(s[i + 2:j - 1]))
                i = j
            else:
                out.append(s[i])
                i += 1
        return ''.join(out)

    def _call(self, inner: str) -> str:
        m = re.match(r'(filter-out|filter|or|call|eval|addprefix)\s+(.*)$', inner, re.S)
        if not m:
            return self.v.get(self.expand(inner).strip(), '')
        fn, rest = m.group(1), m.group(2)
        if fn in ('call', 'eval'):
            return ''
        args = [self.expand(a) for a in _split_args(rest)]
        if fn == 'or':
            return next((a.strip() for a in args if a.strip()), '')
        if fn == 'addprefix':
            return ' '.join(args[0].strip() + w for w in args[1].split())
        pats, words = args[0].split(), args[1].split()
        keep = (lambda w: w in pats) if fn == 'filter' else (lambda w: w not in pats)
        return ' '.join(w for w in words if keep(w))

    def run(self, text: str) -> None:
        text = text.replace('\\\n', ' ')
        stack: list[bool] = []   # whether each open conditional's current branch is taken
        in_define = False
        for raw in text.splitlines():
            line = raw.split('#', 1)[0].rstrip()
            s = line.strip()
            if in_define:
                in_define = s != 'endef'
                continue
            if not s:
                continue
            word = s.split(None, 1)[0]
            if word in ('ifeq', 'ifneq'):
                stack.append(all(stack) and self._cond(s[len(word):].strip()) == (word == 'ifeq'))
            elif word == 'else':
                stack[-1] = not stack[-1] and all(stack[:-1])
            elif word == 'endif':
                stack.pop()
            elif not all(stack):
                continue
            elif word == 'define':
                in_define = True
            elif s.startswith('$(eval') or s.startswith('include') or line.startswith('\t'):
                continue
            else:
                self._assign(s)

    def _cond(self, arg: str) -> bool:
        if not (arg.startswith('(') and arg.endswith(')')):
            raise DepsError(f'conditional form not handled: {arg!r}')
        a, b = _split_args(arg[1:-1])
        return self.expand(a).strip() == self.expand(b).strip()

    def _assign(self, s: str) -> None:
        m = re.match(r'(.+?)\s*(\+=|:=|\?=|=)\s*(.*)$', s)
        if not m:
            raise DepsError(f'make line not handled: {s!r}')
        name, op, val = self.expand(m.group(1)).strip(), m.group(2), m.group(3)
        if op == '+=':
            self.v[name] = (self.v.get(name, '') + ' ' + self.expand(val)).strip()
        elif op == ':=' or op == '=':
            self.v[name] = self.expand(val).strip()
        elif name not in self.v:
            self.v[name] = self.expand(val).strip()

    def enabled(self, group: str) -> list[str]:
        """libvpx's `$(call enabled,GROUP)`: GROUP-yes without GROUP-no."""
        no = set(self.v.get(f'{group}-no', '').split())
        return [w for w in self.v.get(f'{group}-yes', '').split() if w not in no]


def _split_args(s: str) -> list[str]:
    out, depth, cur = [], 0, []
    for ch in s:
        if ch == ',' and depth == 0:
            out.append(''.join(cur))
            cur = []
            continue
        depth += {'(': 1, ')': -1}.get(ch, 0)
        cur.append(ch)
    out.append(''.join(cur))
    return out


def read_config(mk: Path) -> dict[str, str]:
    """`NAME=value` lines of the libs-<target>.mk configure writes."""
    out = {}
    for line in mk.read_text(encoding='utf-8').splitlines():
        m = re.match(r'([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$', line)
        if m:
            out[m.group(1)] = m.group(2).strip()
    return out


def libvpx_sources(src: Path, config: dict[str, str]) -> list[str]:
    """The .c and .asm files of the configured libvpx, relative to its source folder (libs.mk's CODEC_SRCS)."""
    mk = MakeVars(config)
    files: list[str] = []
    for rel, group, prefix in GROUPS:
        mk.run((src / rel).read_text(encoding='utf-8'))
        if group:
            files += [prefix + f for f in mk.enabled(group)]
    keep = []
    for f in dict.fromkeys(files):
        if f.endswith('.c') or (f.endswith('.asm') and f not in ASM_INCLUDES):
            if not (src / f).is_file():
                raise DepsError(f'libvpx lists {f}, which its source does not have')
            keep.append(f)
    return keep


# ---- building

# doc: docs/dev/reference/build.md#third-party-libraries
def _tool(name: str) -> str:
    search = os.environ.get('PATH', os.defpath)
    if os.name == 'nt' and name == 'bash':
        # WSL's bash launchers cannot run configure with our Windows clang and MSYS paths.
        windows = Path(os.environ.get('SystemRoot', r'C:\Windows'))
        aliases = {windows / folder for folder in ('System32', 'Sysnative', 'SysWOW64')}
        if local := os.environ.get('LOCALAPPDATA'):
            aliases.add(Path(local) / 'Microsoft' / 'WindowsApps')
        search = os.pathsep.join(p for p in search.split(os.pathsep) if Path(p.strip('"')) not in aliases)
    found = shutil.which(name, path=search)
    if found:
        return found
    if os.name == 'nt':
        git = Path(os.environ.get('ProgramFiles', r'C:\Program Files')) / 'Git' / 'usr' / 'bin' / f'{name}.exe'
        if git.is_file():
            return str(git)
    raise DepsError(f'{name} not found: libvpx\'s configure and rtcd.pl need it (Git for Windows has both)')


def _run(cmd: list[str], cwd: Path, env: dict | None = None, out: Path | None = None) -> None:
    r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, check=False)
    if r.returncode:
        raise DepsError(f'{" ".join(cmd[:3])}... failed ({r.returncode}):\n{(r.stderr or r.stdout)[-3000:]}')
    if out is not None:
        out.write_text(r.stdout, encoding='utf-8', newline='\n')


def _posix(p: Path) -> str:
    return str(p).replace('\\', '/')


def build_libvpx(target: str, clang: str, jobs: int, force: bool = False) -> Path:
    """build/deps/<target>-avx2 with include/ and lib/libvpx.a; rebuilt only when its stamp changes."""
    prefix = DEPS / f'{target}-{BUILD}'
    bindir = Path(clang).parent
    ar = bindir / ('llvm-ar.exe' if os.name == 'nt' else 'llvm-ar')
    if not ar.is_file():
        ar = Path(shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    nasm = shutil.which('nasm')
    if target == 'windows' and not nasm:
        nasm = str(fetch(NASM_WIN64, DEPS / 'tools') / 'nasm.exe')
    if not nasm:
        raise DepsError('nasm not found: install it (apt install nasm) to build the pinned libvpx')
    flags = [*CFLAGS, MARCH]
    stamp = {'libvpx': LIBVPX.sha256, 'clang': clang, 'nasm': nasm, 'flags': flags, 'configure': CONFIGURE,
             'script': _sha256(Path(__file__))}
    stamp_file = prefix / 'stamp.json'
    if not force and (prefix / 'lib' / 'libvpx.a').is_file() and stamp_file.is_file() \
            and json.loads(stamp_file.read_text(encoding='utf-8')) == stamp:
        return prefix
    src = fetch(LIBVPX, DEPS / 'src')
    work = DEPS / 'build' / f'libvpx-{target}-{BUILD}'
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    print(f'deps: building libvpx {LIBVPX.version} for {target} with {clang}', flush=True)
    env = dict(os.environ)
    bash = _tool('bash')
    # Git for Windows may expose only git.exe on PATH. Its non-login Bash still needs sed, awk and diff.
    env['PATH'] = os.pathsep.join([str(bindir), str(Path(nasm).parent), str(Path(bash).parent), env.get('PATH', '')])
    env.update(CC=Path(clang).name, CXX=Path(clang).name.replace('clang', 'clang++'), AR=ar.name, LD=Path(clang).name,
               AS='nasm', STRIP='true')
    rel_src = os.path.relpath(src, work).replace('\\', '/')
    _run([bash, f'{rel_src}/configure', f'--target={TARGETS[target]}', *CONFIGURE], work, env)
    mk = work / f'libs-{TARGETS[target]}.mk'
    config = read_config(mk)
    if target == 'windows':
        # Win32 threads, as libvpx's MSVC build: configure finds llvm-mingw's winpthreads header, but the runtime
        # links no pthread library; vpx_util/vpx_pthread.h carries libvpx's own Win32 shim for this case.
        cfg_h = work / 'vpx_config.h'
        text = cfg_h.read_text(encoding='utf-8')
        for name in ('HAVE_PTHREAD_H', 'HAVE_PTHREAD_SETNAME_NP'):
            text = re.sub(rf'#define {name} 1\b', f'#define {name} 0', text)
        cfg_h.write_text(text, encoding='utf-8', newline='\n')
    arch = config.get('TGT_ISA', 'x86_64')
    for sym, defs in RTCD:
        _run([_tool('perl'), _posix(src / 'build/make/rtcd.pl'), f'--arch={arch}',
              f'--sym={sym}', f'--config={mk.name}', _posix(src / defs)], work, out=work / f'{sym}.h')
    _run([bash, _posix(src / 'build/make/version.sh'), rel_src, 'vpx_version.h'], work, env)
    config_h = (work / 'vpx_config.h').read_text(encoding='utf-8')
    (work / 'vpx_config.asm').write_text(''.join(
        f'{m.group(1)} equ {m.group(2)}\n' for m in re.finditer(r'#define ([A-Z0-9_]+) ([01])\s*$', config_h, re.M)),
        encoding='utf-8')
    sources = libvpx_sources(src, config) + ['vpx_config.c']
    asflags = config.get('ASFLAGS', '').split()
    objs: list[Path] = []
    jobs_list = []
    for f in sources:
        path = work / f if f == 'vpx_config.c' else src / f
        o = work / 'obj' / (f.replace('/', '_') + '.o')
        objs.append(o)
        if f.endswith('.asm'):
            # relative to `work`: nasm writes the start of the path it is given into the object
            cmd = [nasm, *asflags, f'-I{_posix(work)}/', f'-I{_posix(src)}/', '-o', str(o),
                   _posix(Path(os.path.relpath(path, work)))]
        else:
            extra = next((fl for suf, fl in SIMD_FLAGS if f.endswith(suf)), [])
            if target == 'linux':
                extra = [*extra, '-fPIC', '-D_GNU_SOURCE']
            else:
                # the Win32 shim's trylock answers EBUSY without including errno.h (MSVC's headers bring it in)
                extra = [*extra, '-D_WIN32_WINNT=0x0A00', '-include', 'errno.h']
            cmd = [clang, *flags, *extra, f'-I{work}', f'-I{src}', '-c', str(path), '-o', str(o)]
        jobs_list.append(cmd)
    (work / 'obj').mkdir()
    errors: list[str] = []

    def one(cmd: list[str]) -> None:
        r = subprocess.run(cmd, cwd=work, capture_output=True, text=True, check=False)
        if r.returncode:
            errors.append(f'{cmd[-3] if cmd[0] == clang else cmd[-1]}:\n{r.stderr[-2000:]}')

    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(one, jobs_list))
    if errors:
        raise DepsError('libvpx did not compile:\n' + '\n'.join(errors[:5]))
    if prefix.exists():
        shutil.rmtree(prefix)
    (prefix / 'lib').mkdir(parents=True)
    rsp = work / 'objs.rsp'
    rsp.write_text('\n'.join(_posix(o) for o in objs), encoding='utf-8')
    _run([str(ar), 'crs', str(prefix / 'lib' / 'libvpx.a'), f'@{rsp}'], work)
    inc = prefix / 'include' / 'vpx'
    inc.mkdir(parents=True)
    for h in ('vp8.h', 'vp8dx.h', 'vpx_codec.h', 'vpx_decoder.h', 'vpx_frame_buffer.h', 'vpx_image.h',
              'vpx_integer.h', 'vpx_encoder.h', 'vpx_ext_ratectrl.h', 'vpx_tpl.h'):
        shutil.copy2(src / 'vpx' / h, inc / h)
    (prefix / 'licenses').mkdir()
    shutil.copy2(src / 'LICENSE', prefix / 'licenses' / 'libvpx-LICENSE')
    shutil.copy2(src / 'PATENTS', prefix / 'licenses' / 'libvpx-PATENTS')
    stamp_file.write_text(json.dumps(stamp, indent=1), encoding='utf-8')
    print(f'deps: libvpx {target}: {len(sources)} sources, {prefix / "lib" / "libvpx.a"}', flush=True)
    return prefix


def link_flags(target: str, clang: str, jobs: int, via_wsl: bool = False) -> tuple[list[str], list[str]]:
    """(compile flags, link flags) for code that uses libvpx, building it when needed. On Linux without nasm: the
    distribution's libvpx through pkg-config, said on the console."""
    if target == 'linux' and (via_wsl or not shutil.which('nasm')):
        cmd = ['pkg-config', '--cflags', '--libs', 'vpx']
        if via_wsl:
            cmd = ['wsl.exe', '-d', 'Ubuntu-24.04', '--exec', *cmd]
        r = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if r.returncode:
            raise DepsError('no nasm to build libvpx and no system libvpx (pkg-config vpx): install nasm or '
                            'libvpx-dev')
        print('deps: libvpx: the distribution\'s (pkg-config vpx; install nasm to build the pinned '
              f'{LIBVPX.version})', flush=True)
        words = r.stdout.split()
        return [w for w in words if not w.startswith('-l')], [w for w in words if w.startswith('-l')]
    prefix = build_libvpx(target, clang, jobs)
    return [f'-I{prefix / "include"}'], [str(prefix / 'lib' / 'libvpx.a')]


def vulkan_include() -> Path:
    """The folder holding vulkan/vulkan.h, fetched once. Header-only: nothing is built or linked."""
    return fetch(VULKAN_HEADERS, DEPS / 'src') / 'include'


def sdl3_include() -> Path:
    """The folder holding SDL3/SDL.h (the same headers for both targets): nothing is linked, the library is opened at
    run time."""
    return fetch(SDL3, DEPS / 'src') / 'include'


HD_EXPORTS = ('SDL_HDRumbleSetNoQueue', 'SDL_HDRumbleSetNoQueueBluetooth', 'SDL_HDRumbleSetBluetoothAfterInput')


def patched_sdl3(work: Path) -> Path:
    """Prepare the Windows SDL source with the HD rumble patches shipped by the pinned RenHDrum release."""
    src = work / 'source'
    shutil.copytree(fetch(SDL3, DEPS / 'src'), src)
    patches = fetch(RENHDRUM_SRC, DEPS / 'src') / 'integrations' / 'sdl3' / 'sdl3-patches'
    for name in ('0001-hdrumble.patch', '0002-hdrumble-idle-write.patch', '0003-switch2-raw-hd-rumble.patch'):
        data = (patches / name).read_bytes()
        if name.startswith('0002'):
            # The bridge resolves these extra functions by name from SDL3.dll.
            data = data.replace(b'+int SDLCALL SDL_HDRumbleSet', b'+__declspec(dllexport) int SDLCALL SDL_HDRumbleSet')
        patch = work / name
        patch.write_bytes(data)
        _run(['git', 'apply', '--whitespace=nowarn', '--directory=' + src.relative_to(ROOT).as_posix(),
              str(patch)], ROOT)
    return src


def build_sdl3(clang: str, jobs: int, force: bool = False) -> Path:
    """build/deps/windows-sdl3/SDL3.dll, built from SDL's source with the project's clang (SDL3_CMAKE), CMake and Ninja
    (the project's dev tools, from PyPI); rebuilt only when its stamp changes. Checked after the build: SDL loads
    libusb-1.0.dll by name, does not import it, and has its Switch 2 driver."""
    out = DEPS / 'windows-sdl3'
    bindir = Path(clang).parent
    usb = fetch(LIBUSB_WIN, DEPS / 'src')
    implib, header = usb / 'MinGW64' / 'static' / 'libusb-1.0.dll.a', usb / 'include'   # the release's own layout
    args = [*SDL3_CMAKE, f'-DCMAKE_C_COMPILER={_posix(Path(clang))}',
            f'-DCMAKE_RC_COMPILER={_posix(bindir / "llvm-windres.exe")}', f'-DLibUSB_INCLUDE_PATH={_posix(header)}',
            f'-DLibUSB_LIBRARY={_posix(implib)}']
    stamp = {'sdl3': SDL3.sha256, 'renhdrum': RENHDRUM_SRC.sha256, 'libusb': LIBUSB_WIN.sha256, 'clang': clang,
             'cmake': args, 'script': _sha256(Path(__file__))}
    stamp_file = out / 'stamp.json'
    if not force and (out / 'SDL3.dll').is_file() and stamp_file.is_file() \
            and json.loads(stamp_file.read_text(encoding='utf-8')) == stamp:
        return out
    venv = str(Path(sys.executable).parent)   # the project's environment, also when uv's folder is not on PATH
    cmake = shutil.which('cmake') or shutil.which('cmake', path=venv)
    ninja = shutil.which('ninja') or shutil.which('ninja', path=venv)
    if not cmake or not ninja:
        raise DepsError('cmake and ninja not found: they are the project\'s dev tools, run this through uv '
                        '(uv run python tools/build/...)')
    work = DEPS / 'build' / 'sdl3-windows'
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    src = patched_sdl3(work)
    print(f'deps: building SDL3 {SDL3.version} with libusb {LIBUSB_WIN.version} loaded at run time, with {clang}',
          flush=True)
    env = dict(os.environ)
    env['PATH'] = os.pathsep.join([str(bindir), env.get('PATH', '')])   # llvm-dlltool names the DLL of the implib
    _run([cmake, '-S', str(src), '-B', str(work), '-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={_posix(Path(ninja))}',
          *args], work.parent, env)
    config = next(work.glob('include-config-*/build_config/SDL_build_config.h'), None)
    text = config.read_text(encoding='utf-8') if config else ''
    if '#define SDL_LIBUSB_DYNAMIC "libusb-1.0.dll"' not in text:
        raise DepsError(f'SDL3: the configuration does not load libusb-1.0.dll at run time (see {config or work})')
    _run([cmake, '--build', str(work), '-j', str(jobs)], work, env)
    dll = work / 'SDL3.dll'
    r = subprocess.run([str(bindir / 'llvm-objdump.exe'), '-p', str(dll)], capture_output=True, text=True, check=False)
    imports = [ln.split(':', 1)[1].strip().lower() for ln in r.stdout.splitlines() if 'DLL Name:' in ln]
    if r.returncode or not imports or any('libusb' in i for i in imports):
        raise DepsError(f'SDL3: {dll} imports libusb (or could not be read): it must open it at run time only')
    exports = set(re.findall(r'\b(SDL_HDRumbleSet\w+)\s*$', r.stdout, re.MULTILINE))
    if not set(HD_EXPORTS) <= exports:
        raise DepsError(f'{dll}: missing HD rumble exports: {", ".join(sorted(set(HD_EXPORTS) - exports))}')
    if b'SDL_JOYSTICK_HIDAPI_SWITCH2' not in dll.read_bytes():
        raise DepsError(f'SDL3: {dll} has no Switch 2 driver')
    out.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(dll, out / 'SDL3.dll')
    stamp_file.write_text(json.dumps(stamp, indent=1), encoding='utf-8')
    return out


def libusb_files() -> list[tuple[Path, str]]:
    """libusb's files for beside the Windows executables, as (file, name there): the DLL SDL opens, its licence, and
    the release's source (LGPL-2.1 sections 4 and 6: the library's source goes with it)."""
    usb, src = fetch(LIBUSB_WIN, DEPS / 'src'), download(LIBUSB_SRC)
    licence = fetch(LIBUSB_SRC, DEPS / 'src') / 'COPYING'
    return [(usb / 'MinGW64' / 'dll' / 'libusb-1.0.dll', 'libusb-1.0.dll'),
            (licence, 'libusb-1.0.LICENSE.txt'), (src, src.name)]


def stb_include() -> Path:
    """The folder holding stb_truetype.h and stb_image.h (build/deps/src/stb-<commit>), fetched once and checked."""
    out = DEPS / 'src' / 'stb-f58f558c'
    for pin in (STB_TRUETYPE, STB_IMAGE):
        dst = out / pin.name
        src = download(pin)
        if not dst.is_file() or _sha256(dst) != pin.sha256:
            out.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
    return out


def runtime_files(target: str, clang: str, jobs: int) -> list[tuple[Path, str]]:
    """The files that go beside a Windows executable, as (file, name there): SDL3.dll (built here), libusb's
    (libusb_files) and renhdrum.dll; none on Linux (the distribution's libSDL3.so.0 is opened, and the HD rumble
    bridge is Windows-only)."""
    if target != 'windows':
        return []
    return [(build_sdl3(clang, jobs) / 'SDL3.dll', 'SDL3.dll'), *libusb_files(),
            (download(RENHDRUM_DLL), 'renhdrum.dll')]


def renhdrum_bridge(target: str) -> tuple[Path, list[Path]] | None:
    """(the bridge's C source, the folders of its header and of renhdrum.h) for the Windows executables; None on
    Linux."""
    if target != 'windows':
        return None
    src = fetch(RENHDRUM_SRC, DEPS / 'src')
    bridge = src / 'integrations' / 'recomp-c' / 'bridge'
    patches = [Path(__file__).with_name(f'renhdrum-{name}.patch') for name in ('bt-pulse', 'speaker-pad')]
    stamp = hashlib.sha256(b''.join(p.read_bytes() for p in patches)).hexdigest()[:16]
    dest = DEPS / 'build' / f'renhdrum-{RENHDRUM_SRC.version}-{stamp}'
    dest.mkdir(parents=True, exist_ok=True)
    source = dest / 'renhdrum_recomp_bridge.c'
    if not source.is_file():
        with tempfile.TemporaryDirectory(dir=dest) as temp:
            work = Path(temp)
            shutil.copyfile(bridge / source.name, work / source.name)
            for patch in patches:
                _run(['git', 'apply', '--whitespace=nowarn', '--directory=' + work.relative_to(ROOT).as_posix(),
                      str(patch)], ROOT)
            (work / source.name).replace(source)
    return source, [dest, bridge, src / 'include']


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--target', default='windows' if os.name == 'nt' else 'linux', choices=sorted(TARGETS))
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--force', action='store_true', help='rebuild even when the stamp matches')
    args = ap.parse_args(argv)
    clang = find_clang()
    if not clang:
        print(f'deps: {NO_CLANG}', file=sys.stderr)
        return 2
    try:
        print(f'deps: {vulkan_include()}')
        print(f'deps: {sdl3_include()}')
        print(f'deps: {stb_include()}')
        if args.target == 'windows':
            build_sdl3(clang, args.jobs, args.force)
        for f, _name in runtime_files(args.target, clang, args.jobs):
            print(f'deps: {f}')
        print(f'deps: {build_libvpx(args.target, clang, args.jobs, args.force)}')
    except DepsError as e:
        print(f'deps: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())

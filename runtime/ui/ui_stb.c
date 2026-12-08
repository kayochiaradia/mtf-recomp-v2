// stb_truetype's and stb_image's implementations (public domain / MIT, Sean Barrett: THIRD_PARTY_NOTICES.md), compiled
// once here from the pinned headers tools/build/deps.py fetches (build/deps/src/stb-<commit>/); third-party code,
// built with its warnings off (tools/build/build.py). stb_image reads PNG only, from memory: the golden-image
// self-test's (runtime/tests/test_ui.c). doc: docs/dev/reference/ui.md#text
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

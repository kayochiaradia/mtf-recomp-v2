// See version.h. tools/build/build.py gives MTF_VERSION to this file alone, so a new version recompiles one object.
#include "version.h"

const char *rt_version(void) { return MTF_VERSION; }

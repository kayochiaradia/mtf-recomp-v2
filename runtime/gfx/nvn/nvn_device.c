// NVNdevice: initialization, device information, timestamps, modes. doc: docs/dev/reference/nvn-objects.md#the-device
//
// The console's driver opens the GPU here; this runtime keeps a record. The device's answers to nvnDeviceGetInteger
// are the driver's own, read from its code by tools/survey/nvn_driver.py (devinfo.tsv); the 17 items the driver fills
// from the GPU at run time keep the values NVN1 gave (an assumption: docs/dev/reference/nvn-objects.md#device-information).
// The driver's handle procedures (texture, image, sampler, uniform-buffer handles) are its own code (kind D): pure
// arithmetic on their arguments. Its debug-callback procedure is an empty function in this release driver, so the game
// gets that one too.
#include <string.h>

#include "gfx_backend.h"
#include "nvn_obj.h"

// The device object's fields that the driver's own code (kind D) reads: +0x8 the flags; +0xb4, +0xbc, +0x10c and
// +0x1dc0 zero, the driver's state without its debug layer (nvnQueueBuilderGetQueueMemorySize reads them, checked by
// tools/survey/nvn_driver.py). The driver's object is at least 0x1dc8 bytes.
#define DEVICE_DRIVER_BYTES 0x1dc8

static void tell_backend(const NvnDevice *d, const char *why);

// NVNboolean nvnDeviceInitialize(NVNdevice *device, const NVNdeviceBuilder *builder)
NVN_HOST(nvnDeviceInitialize) {
    uint8_t *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    if (!g || !b) nvn_fail("nvnDeviceInitialize", "device %p, builder %p", (void *)g, (const void *)b);
    int32_t flags;
    memcpy(&flags, b + 4, 4);   // NVNdeviceBuilder: flags at +4
    memset(g, 0, DEVICE_DRIVER_BYTES);
    NvnDevice *d = nvn_obj_new(&nvn_fam_device, g);
    d->flags = flags;
    memcpy(g + 8, &flags, 4);
    rt_log("nvn: device initialized, flags %#x (debug layer %s)", (unsigned)flags, flags & 0xF ? "asked, not run" : "off");
    tell_backend(d, "initialized");
    ret_x(c, 1);
}

NVN_HOST(nvnDeviceFinalize) { nvn_obj_free(&nvn_fam_device, arg_p(c, 0), "nvnDeviceFinalize"); }
NVN_HOST(nvnDeviceSetDebugLabel) { nvn_label(&nvn_device_of(arg_p(c, 0), "nvnDeviceSetDebugLabel")->h, arg_p(c, 1)); }
NVN_HOST(nvnDeviceGetFlags) { ret_x(c, (uint32_t)nvn_device_of(arg_p(c, 0), "nvnDeviceGetFlags")->flags); }

// void nvnDeviceGetInteger(const NVNdevice *device, NVNdeviceInfo item, int *value)
NVN_HOST(nvnDeviceGetInteger) {
    nvn_device_of(arg_p(c, 0), "nvnDeviceGetInteger");
    int item = nvn_arg_i32(c, 1);
    int32_t *out = arg_p(c, 2), v = 0;
    if (!out) nvn_fail("nvnDeviceGetInteger", "NULL result for item %#x", item);
    if (!nvn_devinfo(item, &v)) nvn_note("nvnDeviceGetInteger", "item %#x the driver does not answer: 0", item);
    *out = v;
}

// uint64_t nvnDeviceGetCurrentTimestampInNanoseconds(const NVNdevice *device): the GPU clock. Ours counts host
// nanoseconds from the run's start; counters (ReportCounter) write the same clock, so the game's differences hold.
NVN_HOST(nvnDeviceGetCurrentTimestampInNanoseconds) {
    nvn_device_of(arg_p(c, 0), "nvnDeviceGetCurrentTimestampInNanoseconds");
    ret_x(c, nvn_now_ns());
}

// uint64_t nvnDeviceGetTimestampInNanoseconds(const NVNdevice *device, const NVNcounterData *counter): the driver
// scales the counter's timestamp (+8) by the GPU clock's ratio; ours is already in nanoseconds.
NVN_HOST(nvnDeviceGetTimestampInNanoseconds) {
    nvn_device_of(arg_p(c, 0), "nvnDeviceGetTimestampInNanoseconds");
    const uint8_t *counter = arg_p(c, 1);
    uint64_t t = 0;
    if (counter) memcpy(&t, counter + 8, 8);
    ret_x(c, t);
}

// The back end draws with the device's flags and modes: told at initialization and at each change (logged).
static void tell_backend(const NvnDevice *d, const char *why) {
    GfxDevice g = {(uint32_t)d->flags, d->depth_mode, d->window_origin};
    rt_log("nvn: device %s: flags %#x, depth mode %d (%s), window origin %d (%s)", why, g.flags, g.depth_mode,
           g.depth_mode == NVN_DEPTH_MODE_NEAR_IS_ZERO ? "near is 0" : "near is -w",
           g.window_origin, g.window_origin == NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT ? "upper left" : "lower left");
    gfx_backend()->device(&g);
}

NVN_HOST(nvnDeviceSetWindowOriginMode) {
    NvnDevice *d = nvn_device_of(arg_p(c, 0), "SetWindowOriginMode");
    d->window_origin = nvn_arg_i32(c, 1);
    tell_backend(d, "window origin set");
}
NVN_HOST(nvnDeviceGetWindowOriginMode) { ret_x(c, (uint32_t)nvn_device_of(arg_p(c, 0), "GetWindowOriginMode")->window_origin); }
NVN_HOST(nvnDeviceSetDepthMode) {
    NvnDevice *d = nvn_device_of(arg_p(c, 0), "nvnDeviceSetDepthMode");
    d->depth_mode = nvn_arg_i32(c, 1);
    tell_backend(d, "depth mode set");
}
NVN_HOST(nvnDeviceGetDepthMode) { ret_x(c, (uint32_t)nvn_device_of(arg_p(c, 0), "nvnDeviceGetDepthMode")->depth_mode); }

// int nvnDeviceGenerateDebugDomainId(const NVNdevice *device, const char *name): ids for debug groups, from 1.
NVN_HOST(nvnDeviceGenerateDebugDomainId) {
    static int32_t next;
    nvn_device_of(arg_p(c, 0), "nvnDeviceGenerateDebugDomainId");
    ret_x(c, (uint32_t)__atomic_add_fetch(&next, 1, __ATOMIC_RELAXED));
}

// The fast-clear registrations (nvnDeviceRegisterFastClear{Color,Colori,Colorui,Depth,Stencil}[Index]) tell the
// console's compression which clear values to keep fast. They change no result: the values are counted and logged.
static void fast_clear(Cpu *c, const char *proc) {
    nvn_device_of(arg_p(c, 0), proc);
    nvn_note(proc, "fast-clear value registered (a compression hint; no effect on results)");
    ret_x(c, 1);
}
NVN_HOST(nvnDeviceRegisterFastClearColor) { fast_clear(c, "nvnDeviceRegisterFastClearColor"); }
NVN_HOST(nvnDeviceRegisterFastClearColori) { fast_clear(c, "nvnDeviceRegisterFastClearColori"); }
NVN_HOST(nvnDeviceRegisterFastClearColorui) { fast_clear(c, "nvnDeviceRegisterFastClearColorui"); }
NVN_HOST(nvnDeviceRegisterFastClearDepth) { fast_clear(c, "nvnDeviceRegisterFastClearDepth"); }
NVN_HOST(nvnDeviceRegisterFastClearStencil) { fast_clear(c, "nvnDeviceRegisterFastClearStencil"); }
NVN_HOST(nvnDeviceRegisterFastClearColorIndex) { fast_clear(c, "nvnDeviceRegisterFastClearColorIndex"); }
NVN_HOST(nvnDeviceRegisterFastClearColoriIndex) { fast_clear(c, "nvnDeviceRegisterFastClearColoriIndex"); }
NVN_HOST(nvnDeviceRegisterFastClearColoruiIndex) { fast_clear(c, "nvnDeviceRegisterFastClearColoruiIndex"); }
NVN_HOST(nvnDeviceRegisterFastClearDepthIndex) { fast_clear(c, "nvnDeviceRegisterFastClearDepthIndex"); }
NVN_HOST(nvnDeviceRegisterFastClearStencilIndex) { fast_clear(c, "nvnDeviceRegisterFastClearStencilIndex"); }

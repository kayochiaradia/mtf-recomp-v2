// time:u: clocks and time zones (nn::timesrv::detail::service::IStaticService and the interfaces it hands out).
// doc: docs/dev/reference/services.md#timeu
// Written for mtf-recomp-v2 from switchbrew's "Time services" page (command ids, the clock context and time point
// layouts) and, for the shared memory's Switch 2 layout, from what this SDK's own reader reads (measured: the lifted
// nn::time::detail::SharedMemoryClient, docs/dev/reference/services.md#the-time-shared-memory); no code copied.
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "services.h"

#define SHM_SIZE 0x1000

typedef struct { int64_t value; uint8_t source_id[16]; } SteadyClockTimePoint;
typedef struct { int64_t offset; SteadyClockTimePoint point; } SystemClockContext;
_Static_assert(sizeof(SystemClockContext) == 0x20, "SystemClockContext");

// The steady clock as this SDK reads it: a 0x38-byte entry whose value at time now (ns from the system tick) is
// clamp(((now - base) * rate) >> shift + offset, limit) + now, the clamp a min when rate >= 0 (a max otherwise), and
// the clock's source id. With rate 0 and offset = limit = 0 the steady clock counts seconds of the system tick, which
// counts from the process start (kern_time.c).
typedef struct {
    int64_t base_ns, rate, shift, offset_ns, limit_ns;
    uint8_t source_id[16];
} SteadyEntry;
_Static_assert(sizeof(SteadyEntry) == 0x38, "SteadyEntry");

// Offsets in the shared memory, each a u32 generation counter followed by two copies (the reader takes copy
// counter & 1 and retries when the counter moved): user system clock 0x38 (copies at +8, 0x20 each), network
// system clock 0x80 (same shape), automatic correction 0xC8 (bools at +4), steady clock 0xD0 (copies at +8, 0x38
// each). [0, 0x38) is not read by this SDK and stays zero.
enum { OFF_USER = 0x38, OFF_NETWORK = 0x80, OFF_AUTO = 0xC8, OFF_STEADY = 0xD0 };

static struct {
    PlatMutex lock;
    KObject *shm;
    uint8_t source_id[16];
    SystemClockContext user;
} g_time = {PLAT_MUTEX_INIT, NULL, {0}, {0, {0, {0}}}};

static void put(uint8_t *mem, uint32_t at, const void *v, uint32_t n, uint32_t first) {
    memcpy(mem + at + first, v, n);   // copy 0: counter 0 selects it
}

static void time_init_locked(void) {
    if (g_time.shm) return;
    if (!plat_random(g_time.source_id, sizeof g_time.source_id)) memset(g_time.source_id, 0x5a, 16);
    // the steady clock reads 0 s now (its count starts with the process); the user clock's offset puts the host's
    // wall clock on it
    g_time.user.offset = (int64_t)(plat_unix_time_ns() / 1000000000ull);
    g_time.user.point.value = 0;
    memcpy(g_time.user.point.source_id, g_time.source_id, 16);
    uint8_t mem[SHM_SIZE] = {0};
    SteadyEntry steady = {0};
    memcpy(steady.source_id, g_time.source_id, 16);
    put(mem, OFF_STEADY, &steady, sizeof steady, 8);
    put(mem, OFF_USER, &g_time.user, sizeof g_time.user, 8);
    // The network clock has not been set from a time server: its context stays zero, whose source id is not the steady
    // clock's, which is how the SDK tells an unset clock (docs/dev/reference/services.md#the-network-clock).
    uint8_t automatic = 1;   // the console's default: the clock follows the network time
    put(mem, OFF_AUTO, &automatic, 1, 4);
    g_time.shm = kern_shmem_new(SHM_SIZE, MEM_PERM_R);
    kern_shmem_write(g_time.shm, 0, mem, SHM_SIZE);
    rt_log("time: clocks set from the host's wall clock (%lld s since 1970); steady clock from the process start",
           (long long)g_time.user.offset);
}

// ---- ITimeZoneService. The device's time zone ("my rule") is the computer's: the console's is the one set in its
// System Settings, the computer's the one its user set. Layouts from switchbrew's "Time services" page (CalendarTime,
// CalendarAdditionalInfo), the same as nxnative's notes.
typedef struct { int16_t year; int8_t month, day, hour, minute, second, pad; } CalendarTime;
typedef struct {
    uint32_t day_of_week, day_of_year;   // 0 = Sunday; 0 = 1 January
    char zone[8];                         // the zone's abbreviation at that time
    uint32_t dst;
    int32_t utc_offset;                   // seconds east of UTC
} CalendarAdditionalInfo;
_Static_assert(sizeof(CalendarTime) == 8 && sizeof(CalendarAdditionalInfo) == 0x18, "time zone layouts");

static void tz_to_calendar_time_with_my_rule(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    int64_t t = 0;
    ipc_in(rq, &t, 0, 8);
    PlatLocalTime lt;
    if (!plat_local_time(t, &lt)) {
        // the console answers a time its rule cannot convert with a time zone result not established here
        rt_say("time: ToCalendarTimeWithMyRule(%lld): the computer cannot convert this time, and the console's answer "
               "is not known here", (long long)t);
        kern_exit_process(79, "a time the computer's time zone cannot convert");
    }
    struct { CalendarTime ct; CalendarAdditionalInfo info; } out = {
        {(int16_t)lt.year, (int8_t)lt.month, (int8_t)lt.day, (int8_t)lt.hour, (int8_t)lt.minute, (int8_t)lt.second, 0},
        {(uint32_t)lt.weekday, (uint32_t)lt.yearday, {0}, (uint32_t)lt.dst, lt.utc_offset}};
    memcpy(out.info.zone, lt.zone, sizeof out.info.zone);
    static int logged;
    if (!logged++)
        rt_log("time: first ToCalendarTimeWithMyRule: %lld -> %04d-%02d-%02d %02d:%02d:%02d (%s, UTC%+d s, dst %d)",
               (long long)t, lt.year, lt.month, lt.day, lt.hour, lt.minute, lt.second, lt.zone, lt.utc_offset, lt.dst);
    IPC_OUT(rs, out);
}

static void tz_location(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    char location[36] = {0};
    if (!plat_zone_name(location)) memcpy(location, "Etc/UTC", 8);
    IPC_OUT(s, location);
}

static const IpcCommand TZ_CMDS[] = {
    {0, "GetDeviceLocationName", tz_location},
    {101, "ToCalendarTimeWithMyRule", tz_to_calendar_time_with_my_rule},
};
static const IpcInterface TZ = {"nn::timesrv::detail::service::ITimeZoneService", TZ_CMDS, COUNT(TZ_CMDS), 0, 0,
                                NULL};

// ---- ISystemClock: the user clock follows the computer's wall clock; the network clock was never set from a time
// server, as on a console with no internet connection. doc: docs/dev/reference/services.md#the-network-clock
#define R_TIME_UNINITIALIZED_CLOCK R_MODULE(116, 103)   // switchbrew "Error codes": 116-103 UninitializedClock
typedef struct { int network; } ClockState;

// 0 GetCurrentTime() -> s64 POSIX time. The network clock answers the console's "clock not set" result.
static void clock_get_current_time(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    if (((ClockState *)self->state)->network) {
        rs->result = R_TIME_UNINITIALIZED_CLOCK;
        return;
    }
    int64_t now = (int64_t)(plat_unix_time_ns() / 1000000000ull);
    IPC_OUT(rs, now);
}

// 2 GetSystemClockContext() -> SystemClockContext: the user clock's, or the network clock's, which is all zero.
static void clock_get_context(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    SystemClockContext ctx = {0};
    if (!((ClockState *)self->state)->network) {
        plat_mutex_lock(&g_time.lock);
        time_init_locked();
        ctx = g_time.user;
        plat_mutex_unlock(&g_time.lock);
    }
    IPC_OUT(rs, ctx);
}

static const IpcCommand CLOCK_CMDS[] = {
    {0, "GetCurrentTime", clock_get_current_time},
    {2, "GetSystemClockContext", clock_get_context},
};
static const IpcInterface CLOCK = {"nn::timesrv::detail::service::ISystemClock", CLOCK_CMDS, COUNT(CLOCK_CMDS), 0, 0,
                                   NULL};
static ClockState USER_CLOCK = {0}, NETWORK_CLOCK = {1};

// ---- IStaticService (time:u)
static void st_get_standard_user_system_clock(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&CLOCK, &USER_CLOCK));
}

static void st_get_standard_network_system_clock(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&CLOCK, &NETWORK_CLOCK));
}

// 200 IsStandardNetworkSystemClockAccuracySufficient() -> bool: false, the network clock was never set.
static void st_is_network_accuracy_sufficient(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint8_t sufficient = 0;
    IPC_OUT(rs, sufficient);
}

static void st_get_time_zone_service(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&TZ, NULL));
}

static void st_get_shared_memory_native_handle(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    plat_mutex_lock(&g_time.lock);
    time_init_locked();
    plat_mutex_unlock(&g_time.lock);
    uint32_t h;
    rs->result = kern_handle_add(g_time.shm, &h);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

static const IpcCommand STATIC_CMDS[] = {
    {0, "GetStandardUserSystemClock", st_get_standard_user_system_clock},
    {1, "GetStandardNetworkSystemClock", st_get_standard_network_system_clock},
    {3, "GetTimeZoneService", st_get_time_zone_service},
    {20, "GetSharedMemoryNativeHandle", st_get_shared_memory_native_handle},
    {200, "IsStandardNetworkSystemClockAccuracySufficient", st_is_network_accuracy_sufficient},
};
static const IpcInterface STATIC = {"time:u (nn::timesrv::detail::service::IStaticService)", STATIC_CMDS,
                                    COUNT(STATIC_CMDS), 0, 0, NULL};

IpcObject *time_u_new(void) { return ipc_object_new(&STATIC, NULL); }

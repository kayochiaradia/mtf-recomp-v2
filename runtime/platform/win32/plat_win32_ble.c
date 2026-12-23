// Bluetooth LE on Windows (see plat_ble.h): WinRT through its C interface. doc: docs/dev/reference/switch2-bluetooth.md#the-transport
//
// Ported from mkw-recomp's runtime/input/switch2_win.c @ d44ba714 (MIT, Copyright (c) 2026 Adrià: THIRD_PARTY_NOTICES.md):
// the watcher, the uncached reads that make the connection, the handler object, the short connection interval, and the
// interfaces llvm-mingw's headers lack, whose ids and method order it has from microsoft/windows-rs (MIT). Ours: a
// transport that knows no controller, events and connections of any device, calls that can be cancelled.
//
// WinRT raises its events on threads of its own: the handlers only queue them for plat_ble_next.
#define COBJMACROS
#include <initguid.h>
#include <roapi.h>
#include <winstring.h>
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Foundation_Collections
#define WIDL_using_Windows_Storage_Streams
#define WIDL_using_Windows_Devices_Bluetooth
#define WIDL_using_Windows_Devices_Bluetooth_Advertisement
#define WIDL_using_Windows_Devices_Bluetooth_GenericAttributeProfile
#define WIDL_using_Windows_Security_Cryptography
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.devices.bluetooth.h>
#include <windows.devices.bluetooth.advertisement.h>
#include <windows.devices.bluetooth.genericattributeprofile.h>
#include <windows.security.cryptography.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/plat_ble.h"
#include "platform/platform.h"

// The headers' names for the generic types used here
#define ADVERT_LIST(f) __FIVector_1_Windows__CDevices__CBluetooth__CAdvertisement__CBluetoothLEManufacturerData##f
#define SERVICES_OP(f) __FIAsyncOperation_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattDeviceServicesResult##f
#define SERVICES(f) __FIVectorView_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattDeviceService##f
#define CHARS_OP(f) __FIAsyncOperation_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattCharacteristicsResult##f
#define CHARS(f) __FIVectorView_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattCharacteristic##f
#define DESCS_OP(f) __FIAsyncOperation_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattDescriptorsResult##f
#define DESCS(f) __FIVectorView_1_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattDescriptor##f
#define STATUS_OP(f) __FIAsyncOperation_1_GattCommunicationStatus##f
#define DEVICE_OP(f) __FIAsyncOperation_1_Windows__CDevices__CBluetooth__CBluetoothLEDevice##f
#define ADAPTER_OP(f) __FIAsyncOperation_1_Windows__CDevices__CBluetooth__CBluetoothAdapter##f
#define ON_VALUE_IID IID___FITypedEventHandler_2_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattCharacteristic_Windows__CDevices__CBluetooth__CGenericAttributeProfile__CGattValueChangedEventArgs
#define ON_STATUS_IID IID___FITypedEventHandler_2_Windows__CDevices__CBluetooth__CBluetoothLEDevice_IInspectable
#define ON_ADVERT_IID IID___FITypedEventHandler_2_Windows__CDevices__CBluetooth__CAdvertisement__CBluetoothLEAdvertisementWatcher_Windows__CDevices__CBluetooth__CAdvertisement__CBluetoothLEAdvertisementReceivedEventArgs

// ---- interfaces the headers lack: IInspectable's six slots, then their own methods
typedef struct Obj Obj;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Obj *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(Obj *);
    ULONG (STDMETHODCALLTYPE *Release)(Obj *);
    void *inspectable[3];
    void *m[4];
} ObjVtbl;
struct Obj { const ObjVtbl *v; };
#define CALL_OUT(o, i, out) ((HRESULT (STDMETHODCALLTYPE *)(Obj *, void *))(o)->v->m[i])(o, out)
#define CALL_IN_OUT(o, i, in, out) ((HRESULT (STDMETHODCALLTYPE *)(Obj *, void *, void *))(o)->v->m[i])(o, in, out)
// IBluetoothLEDevice3: .., GetGattServicesWithCacheModeAsync(mode, out) is its fourth
DEFINE_GUID(IID_Device3, 0xaee9e493, 0x44ac, 0x40dc, 0xaf, 0x33, 0xb2, 0xc1, 0x3c, 0x01, 0xca, 0x46);
#define GET_SERVICES(o, mode, out) \
    ((HRESULT (STDMETHODCALLTYPE *)(Obj *, BluetoothCacheMode, SERVICES_OP() **))(o)->v->m[3])(o, mode, out)
// Windows 11: IBluetoothLEDevice6: GetConnectionParameters, GetConnectionPhy, RequestPreferredConnectionParameters(in,
// out). IBluetoothLEPreferredConnectionParametersStatics: Balanced, ThroughputOptimized, PowerOptimized
DEFINE_GUID(IID_Device6, 0xca7190ef, 0x0cae, 0x573c, 0xa1, 0xca, 0xe1, 0xfc, 0x5b, 0xfc, 0x39, 0xe2);
DEFINE_GUID(IID_Preferred, 0x0e3e8edc, 0x2751, 0x55aa, 0xa8, 0x38, 0x8f, 0xae, 0xee, 0x81, 0x8d, 0x72);
// IBufferByteAccess: IUnknown's three slots, then Buffer(out)
DEFINE_GUID(IID_Bytes, 0x905a0fef, 0xbc53, 0x11df, 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda);

enum { MAX_LINKS = 8, MAX_CHARS = 8, MAX_SERVICES = 8, QUEUE = 256 };
typedef struct {
    uint64_t address;                    // 0: free
    IBluetoothLEDevice *dev;
    IGattDeviceService *service[MAX_SERVICES];
    int services;
    IGattCharacteristic *ch[MAX_CHARS];
    EventRegistrationToken on_value[MAX_CHARS], on_status;
    Obj *fast;                           // the request for a short interval, which holds while it lives
} Link;

static struct {
    PlatMutex lock;                      // the queue and which links there are
    PlatCond more;
    PlatBleEvent q[QUEUE];
    int head, count;
    Link link[MAX_LINKS];
    int cancel;                          // atomic
    uint16_t company;
    ICryptographicBufferStatics *buffers;
    IBluetoothLEDeviceStatics *devices;
    IBluetoothLEAdvertisementWatcher *watcher;
    EventRegistrationToken on_advert;
} g;

#define RELEASE(p) do { if (p) IUnknown_Release((IUnknown *)(p)), (p) = NULL; } while (0)

// ---- the queue
static void post(const PlatBleEvent *e) {
    plat_mutex_lock(&g.lock);
    if (g.count < QUEUE) g.q[(g.head + g.count++) % QUEUE] = *e;   // full: lost, as over the air
    plat_cond_signal(&g.more);
    plat_mutex_unlock(&g.lock);
}

int plat_ble_next(PlatBleEvent *e, uint64_t ns) {
    plat_mutex_lock(&g.lock);
    if (!g.count && ns) plat_cond_wait_ns(&g.more, &g.lock, ns);
    int some = g.count > 0;
    if (some) *e = g.q[g.head], g.head = (g.head + 1) % QUEUE, g.count--;
    plat_mutex_unlock(&g.lock);
    return some;
}

static void take_bytes(IBuffer *b, PlatBleEvent *e) {
    struct Bytes { HRESULT (STDMETHODCALLTYPE **v)(void *, BYTE **); } *bytes = NULL;
    UINT32 n = 0;
    BYTE *p = NULL;
    if (!b || FAILED(IBuffer_get_Length(b, &n)) || FAILED(IBuffer_QueryInterface(b, &IID_Bytes, (void **)&bytes))) return;
    if (SUCCEEDED(bytes->v[3](bytes, &p)) && p) {
        e->n = n < sizeof e->data ? (int)n : (int)sizeof e->data;
        memcpy(e->data, p, (size_t)e->n);
    }
    RELEASE(bytes);
}

// ---- event handlers: one object for every TypedEventHandler, its Invoke given to fn
typedef struct Handler Handler;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Handler *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(Handler *);
    ULONG (STDMETHODCALLTYPE *Release)(Handler *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Handler *, void *, void *);
} HandlerVtbl;
struct Handler {
    const HandlerVtbl *v;
    const IID *iid;
    void (*fn)(const Handler *, void *sender, void *args);
    LONG refs;
    uint64_t address;
    int characteristic;
};
static HRESULT STDMETHODCALLTYPE handler_query(Handler *h, REFIID iid, void **out) {
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IAgileObject) && !IsEqualIID(iid, h->iid))
        return E_NOINTERFACE;
    InterlockedIncrement(&h->refs);
    *out = h;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE handler_addref(Handler *h) { return (ULONG)InterlockedIncrement(&h->refs); }
static ULONG STDMETHODCALLTYPE handler_release(Handler *h) {
    LONG n = InterlockedDecrement(&h->refs);
    if (!n) free(h);
    return (ULONG)n;
}
static HRESULT STDMETHODCALLTYPE handler_invoke(Handler *h, void *sender, void *args) {
    h->fn(h, sender, args);
    return S_OK;
}
static Handler *handler(const IID *iid, void (*fn)(const Handler *, void *, void *), uint64_t address, int ch) {
    static const HandlerVtbl VTBL = {handler_query, handler_addref, handler_release, handler_invoke};
    Handler *h = calloc(1, sizeof *h);
    if (h) *h = (Handler){&VTBL, iid, fn, 1, address, ch};
    return h;
}

static void on_advert(const Handler *h, void *sender, void *args) {
    (void)h, (void)sender;
    IBluetoothLEAdvertisementReceivedEventArgs *a = args;
    IBluetoothLEAdvertisement *adv = NULL;
    ADVERT_LIST() *list = NULL;
    UINT32 n = 0;
    PlatBleEvent e = {.kind = PLAT_BLE_ADVERT, .at = plat_now_ns()};
    if (FAILED(IBluetoothLEAdvertisementReceivedEventArgs_get_BluetoothAddress(a, &e.address)) ||
        FAILED(IBluetoothLEAdvertisementReceivedEventArgs_get_Advertisement(a, &adv))) return;
    if (SUCCEEDED(IBluetoothLEAdvertisement_get_ManufacturerData(adv, &list)) && list) ADVERT_LIST(_get_Size)(list, &n);
    for (UINT32 i = 0; i < n; i++) {
        IBluetoothLEManufacturerData *m = NULL;
        IBuffer *b = NULL;
        UINT16 company = 0;
        if (FAILED(ADVERT_LIST(_GetAt)(list, i, &m))) continue;
        if (SUCCEEDED(IBluetoothLEManufacturerData_get_CompanyId(m, &company)) && company == g.company &&
            SUCCEEDED(IBluetoothLEManufacturerData_get_Data(m, &b)))
            take_bytes(b, &e), post(&e);
        RELEASE(b);
        RELEASE(m);
    }
    RELEASE(list);
    RELEASE(adv);
}

static void on_value(const Handler *h, void *sender, void *args) {
    (void)sender;
    IBuffer *b = NULL;
    PlatBleEvent e = {.kind = PLAT_BLE_VALUE, .address = h->address, .characteristic = h->characteristic,
                      .at = plat_now_ns()};
    if (FAILED(IGattValueChangedEventArgs_get_CharacteristicValue((IGattValueChangedEventArgs *)args, &b))) return;
    take_bytes(b, &e);
    RELEASE(b);
    post(&e);
}

static void on_status(const Handler *h, void *sender, void *args) {
    (void)args;
    BluetoothConnectionStatus st = BluetoothConnectionStatus_Connected;
    IBluetoothLEDevice_get_ConnectionStatus((IBluetoothLEDevice *)sender, &st);
    if (st == BluetoothConnectionStatus_Disconnected)
        post(&(PlatBleEvent){.kind = PLAT_BLE_GONE, .address = h->address, .at = plat_now_ns()});
}

// ---- WinRT's own
static HRESULT factory(const wchar_t *cls, const IID *iid, void *out) {
    HSTRING_HEADER hh;
    HSTRING s;
    HRESULT hr = WindowsCreateStringReference(cls, (UINT32)wcslen(cls), &hh, &s);
    return FAILED(hr) ? hr : RoGetActivationFactory(s, iid, out);
}

// Waits for an IAsyncOperation of any kind; 1 when it completed.
static int finished(void *op, int ms) {
    IAsyncInfo *info = NULL;
    AsyncStatus st = Started;
    if (!op || FAILED(IUnknown_QueryInterface((IUnknown *)op, &IID_IAsyncInfo, (void **)&info))) return 0;
    for (uint64_t end = plat_now_ns() + (uint64_t)ms * 1000000; plat_now_ns() < end; plat_sleep_ns(2000000))
        if (FAILED(IAsyncInfo_get_Status(info, &st)) || st != Started || __atomic_load_n(&g.cancel, __ATOMIC_RELAXED))
            break;
    if (st == Started) IAsyncInfo_Cancel(info);
    RELEASE(info);
    return st == Completed;
}

static int parse_uuid(const char *s, GUID *out) {
    unsigned a, d[10];
    if (sscanf(s, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &d[0], &d[1], &d[2], &d[3], &d[4], &d[5], &d[6], &d[7],
               &d[8], &d[9]) != 11) return 0;
    *out = (GUID){a, (unsigned short)d[0], (unsigned short)d[1], {0}};
    for (int i = 0; i < 8; i++) out->Data4[i] = (unsigned char)d[2 + i];
    return 1;
}

static void close_object(void *p) {
    IClosable *c = NULL;
    if (p && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)p, &IID_IClosable, (void **)&c))) IClosable_Close(c);
    RELEASE(c);
}

// ---- open and close
// The default adapter's address, last byte first
static int find_adapter(uint8_t own[6], char *why, size_t cap) {
    IBluetoothAdapterStatics *st = NULL;
    ADAPTER_OP() *op = NULL;
    IBluetoothAdapter *a = NULL;
    UINT64 address = 0;
    boolean le = 0;
    if (SUCCEEDED(factory(RuntimeClass_Windows_Devices_Bluetooth_BluetoothAdapter, &IID_IBluetoothAdapterStatics, &st)) &&
        SUCCEEDED(IBluetoothAdapterStatics_GetDefaultAsync(st, &op)) && finished(op, 5000))
        ADAPTER_OP(_GetResults)(op, &a);
    RELEASE(op);
    RELEASE(st);
    if (!a) return snprintf(why, cap, "this PC has no Bluetooth, or it is off"), 0;
    IBluetoothAdapter_get_BluetoothAddress(a, &address);
    IBluetoothAdapter_get_IsLowEnergySupported(a, &le);
    RELEASE(a);
    for (int i = 0; i < 6; i++) own[i] = (uint8_t)(address >> 8 * i);
    return le || (snprintf(why, cap, "this PC's Bluetooth has no low energy mode"), 0);
}

static int start_watcher(void) {
    HSTRING_HEADER hh;
    HSTRING name;
    IInspectable *w = NULL;
    const wchar_t *cls = RuntimeClass_Windows_Devices_Bluetooth_Advertisement_BluetoothLEAdvertisementWatcher;
    if (FAILED(WindowsCreateStringReference(cls, (UINT32)wcslen(cls), &hh, &name)) || FAILED(RoActivateInstance(name, &w)))
        return 0;
    HRESULT hr = IInspectable_QueryInterface(w, &IID_IBluetoothLEAdvertisementWatcher, (void **)&g.watcher);
    RELEASE(w);
    Handler *h = handler(&ON_ADVERT_IID, on_advert, 0, 0);
    if (FAILED(hr) || !h) return 0;
    IBluetoothLEAdvertisementWatcher_put_ScanningMode(g.watcher, BluetoothLEScanningMode_Active);
    hr = IBluetoothLEAdvertisementWatcher_add_Received(g.watcher, (void *)h, &g.on_advert);
    RELEASE(h);
    return SUCCEEDED(hr) && SUCCEEDED(IBluetoothLEAdvertisementWatcher_Start(g.watcher));
}

int plat_ble_open(uint16_t company, uint8_t own[6], char *why, size_t cap) {
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return snprintf(why, cap, "Windows Runtime does not start"), 0;
    g.company = company;
    if (!find_adapter(own, why, cap)) return 0;
    if (FAILED(factory(RuntimeClass_Windows_Security_Cryptography_CryptographicBuffer, &IID_ICryptographicBufferStatics,
                       &g.buffers)) ||
        FAILED(factory(RuntimeClass_Windows_Devices_Bluetooth_BluetoothLEDevice, &IID_IBluetoothLEDeviceStatics, &g.devices)))
        return snprintf(why, cap, "this Windows lacks Bluetooth LE"), 0;
    return start_watcher() || (snprintf(why, cap, "Windows refused to look for controllers"), 0);
}

void plat_ble_cancel(void) { __atomic_store_n(&g.cancel, 1, __ATOMIC_RELAXED); }

void plat_ble_close(void) {
    if (g.watcher) {
        IBluetoothLEAdvertisementWatcher_Stop(g.watcher);
        IBluetoothLEAdvertisementWatcher_remove_Received(g.watcher, g.on_advert);
    }
    RELEASE(g.watcher);
    for (int i = 0; i < MAX_LINKS; i++)
        if (g.link[i].address) plat_ble_disconnect(g.link[i].address);
    RELEASE(g.devices);
    RELEASE(g.buffers);
    g.head = g.count = 0;
    __atomic_store_n(&g.cancel, 0, __ATOMIC_RELAXED);
}

// ---- a connection
static Link *link_of(uint64_t address) {   // address 0: a free one
    plat_mutex_lock(&g.lock);
    Link *l = NULL;
    for (int i = 0; i < MAX_LINKS && !l; i++)
        if (g.link[i].address == address) l = &g.link[i];
    plat_mutex_unlock(&g.lock);
    return l;
}

// The characteristics of one service that were asked for; 1 when it has any (the service is then kept open)
static int find_characteristics(Link *l, IGattDeviceService *service, const GUID *want, int n) {
    IGattDeviceService3 *s3 = NULL;
    CHARS_OP() *op = NULL;
    IGattCharacteristicsResult *r = NULL;
    CHARS() *list = NULL;
    UINT32 count = 0;
    int any = 0;
    if (SUCCEEDED(IGattDeviceService_QueryInterface(service, &IID_IGattDeviceService3, (void **)&s3)) &&
        SUCCEEDED(IGattDeviceService3_GetCharacteristicsWithCacheModeAsync(s3, BluetoothCacheMode_Uncached, &op)) &&
        finished(op, 10000) && SUCCEEDED(CHARS_OP(_GetResults)(op, &r)) && r &&
        SUCCEEDED(IGattCharacteristicsResult_get_Characteristics(r, &list)) && list)
        CHARS(_get_Size)(list, &count);
    for (UINT32 i = 0; i < count; i++) {
        IGattCharacteristic *c = NULL;
        GUID uuid;
        if (FAILED(CHARS(_GetAt)(list, i, &c))) continue;
        HRESULT hr = IGattCharacteristic_get_Uuid(c, &uuid);
        for (int k = 0; k < n && c && SUCCEEDED(hr); k++)
            if (!l->ch[k] && IsEqualGUID(&uuid, &want[k])) l->ch[k] = c, c = NULL, any = 1;
        RELEASE(c);
    }
    RELEASE(list);
    RELEASE(r);
    RELEASE(op);
    RELEASE(s3);
    return any;
}

// Its services, read from the device and not from Windows' memory of it: this read is what connects.
static int find_services(Link *l, const GUID *want, int n) {
    Obj *d3 = NULL;
    SERVICES_OP() *op = NULL;
    IGattDeviceServicesResult *r = NULL;
    SERVICES() *list = NULL;
    GattCommunicationStatus st = GattCommunicationStatus_Unreachable;
    UINT32 count = 0;
    if (SUCCEEDED(IBluetoothLEDevice_QueryInterface(l->dev, &IID_Device3, (void **)&d3)) &&
        SUCCEEDED(GET_SERVICES(d3, BluetoothCacheMode_Uncached, &op)) && finished(op, 20000) &&
        SUCCEEDED(SERVICES_OP(_GetResults)(op, &r)) && r && SUCCEEDED(IGattDeviceServicesResult_get_Status(r, &st)) &&
        st == GattCommunicationStatus_Success && SUCCEEDED(IGattDeviceServicesResult_get_Services(r, &list)) && list)
        SERVICES(_get_Size)(list, &count);
    for (UINT32 i = 0; i < count; i++) {
        IGattDeviceService *s = NULL;
        if (FAILED(SERVICES(_GetAt)(list, i, &s))) continue;
        if (l->services < MAX_SERVICES && find_characteristics(l, s, want, n)) l->service[l->services++] = s;
        else RELEASE(s);
    }
    RELEASE(list);
    RELEASE(r);
    RELEASE(op);
    RELEASE(d3);
    return st == GattCommunicationStatus_Success;
}

// Asks Windows 11 for its shortest connection interval: its usual one adds tens of milliseconds to a controller.
static void prefer_fast(Link *l) {
    Obj *d6 = NULL, *kinds = NULL, *fast = NULL;
    if (SUCCEEDED(IBluetoothLEDevice_QueryInterface(l->dev, &IID_Device6, (void **)&d6)) &&
        SUCCEEDED(factory(L"Windows.Devices.Bluetooth.BluetoothLEPreferredConnectionParameters", &IID_Preferred, &kinds)) &&
        SUCCEEDED(CALL_OUT(kinds, 1, &fast)) && fast)
        CALL_IN_OUT(d6, 2, fast, &l->fast);
    RELEASE(fast);
    RELEASE(kinds);
    RELEASE(d6);
}

int plat_ble_connect(uint64_t address, const char *const *uuid, int n, unsigned *found) {
    GUID want[MAX_CHARS];
    DEVICE_OP() *op = NULL;
    Link *l = link_of(0);
    *found = 0;
    if (!l || n > MAX_CHARS) return 0;
    RoInitialize(RO_INIT_MULTITHREADED);   // this thread's own; again is harmless
    for (int k = 0; k < n; k++)
        if (!parse_uuid(uuid[k], &want[k])) return 0;
    plat_mutex_lock(&g.lock);
    *l = (Link){.address = address};
    plat_mutex_unlock(&g.lock);
    if (SUCCEEDED(IBluetoothLEDeviceStatics_FromBluetoothAddressAsync(g.devices, address, &op)) && finished(op, 10000))
        DEVICE_OP(_GetResults)(op, &l->dev);
    RELEASE(op);
    if (!l->dev) return 0;   // plat_ble_disconnect frees the link
    Handler *h = handler(&ON_STATUS_IID, on_status, address, 0);
    if (h) IBluetoothLEDevice_add_ConnectionStatusChanged(l->dev, (void *)h, &l->on_status);
    RELEASE(h);
    if (!find_services(l, want, n)) return 0;
    for (int k = 0; k < n; k++)
        if (l->ch[k]) *found |= 1u << k;
    prefer_fast(l);
    return 1;
}

void plat_ble_disconnect(uint64_t address) {
    Link *l = address ? link_of(address) : NULL;
    if (!l) return;
    for (int k = 0; k < MAX_CHARS; k++) {
        if (l->ch[k] && l->on_value[k].value) IGattCharacteristic_remove_ValueChanged(l->ch[k], l->on_value[k]);
        RELEASE(l->ch[k]);
    }
    for (int i = 0; i < l->services; i++) {
        close_object(l->service[i]);
        RELEASE(l->service[i]);
    }
    close_object(l->fast);
    RELEASE(l->fast);
    if (l->dev && l->on_status.value) IBluetoothLEDevice_remove_ConnectionStatusChanged(l->dev, l->on_status);
    close_object(l->dev);   // Windows ends the connection once nothing holds the device
    RELEASE(l->dev);
    plat_mutex_lock(&g.lock);
    *l = (Link){0};
    plat_mutex_unlock(&g.lock);
}

static IGattCharacteristic *characteristic(uint64_t address, int k) {
    const Link *l = address ? link_of(address) : NULL;
    return l && k >= 0 && k < MAX_CHARS ? l->ch[k] : NULL;
}

static int succeeded(STATUS_OP() *op) {   // a GATT write's outcome; releases it
    GattCommunicationStatus st = GattCommunicationStatus_Unreachable;
    if (finished(op, 5000)) STATUS_OP(_GetResults)(op, &st);
    RELEASE(op);
    return st == GattCommunicationStatus_Success;
}

int plat_ble_listen(uint64_t address, int k) {
    IGattCharacteristic *c = characteristic(address, k);
    Handler *h = c ? handler(&ON_VALUE_IID, on_value, address, k) : NULL;
    STATUS_OP() *op = NULL;
    if (!h) return 0;
    HRESULT hr = IGattCharacteristic_add_ValueChanged(c, (void *)h, &link_of(address)->on_value[k]);
    RELEASE(h);
    return SUCCEEDED(hr) && SUCCEEDED(IGattCharacteristic_WriteClientCharacteristicConfigurationDescriptorAsync(
                                c, GattClientCharacteristicConfigurationDescriptorValue_Notify, &op)) && succeeded(op);
}

int plat_ble_write(uint64_t address, int k, const uint8_t *d, size_t n) {
    IGattCharacteristic *c = characteristic(address, k);
    IBuffer *b = NULL;
    STATUS_OP() *op = NULL;
    if (!c || FAILED(ICryptographicBufferStatics_CreateFromByteArray(g.buffers, (UINT32)n, (BYTE *)d, &b))) return 0;
    HRESULT hr = IGattCharacteristic_WriteValueWithOptionAsync(c, b, GattWriteOption_WriteWithoutResponse, &op);
    RELEASE(b);
    RELEASE(op);   // nothing answers: nothing to wait for
    return SUCCEEDED(hr);
}

int plat_ble_describe(uint64_t address, int k, const char *uuid, const uint8_t *data, size_t n) {
    IGattCharacteristic *c = characteristic(address, k);
    IGattCharacteristic3 *c3 = NULL;
    DESCS_OP() *op = NULL;
    IGattDescriptorsResult *r = NULL;
    DESCS() *list = NULL;
    IGattDescriptor *d = NULL;
    STATUS_OP() *write = NULL;
    IBuffer *b = NULL;
    GUID id;
    int ok = 0;
    if (c && parse_uuid(uuid, &id) && SUCCEEDED(IGattCharacteristic_QueryInterface(c, &IID_IGattCharacteristic3, (void **)&c3)) &&
        SUCCEEDED(IGattCharacteristic3_GetDescriptorsForUuidAsync(c3, id, &op)) && finished(op, 5000) &&
        SUCCEEDED(DESCS_OP(_GetResults)(op, &r)) && r && SUCCEEDED(IGattDescriptorsResult_get_Descriptors(r, &list)) && list &&
        SUCCEEDED(DESCS(_GetAt)(list, 0, &d)) && d &&
        SUCCEEDED(ICryptographicBufferStatics_CreateFromByteArray(g.buffers, (UINT32)n, (BYTE *)data, &b)) &&
        SUCCEEDED(IGattDescriptor_WriteValueAsync(d, b, &write)))
        ok = succeeded(write);
    RELEASE(b);
    RELEASE(d);
    RELEASE(list);
    RELEASE(r);
    RELEASE(op);
    RELEASE(c3);
    return ok;
}

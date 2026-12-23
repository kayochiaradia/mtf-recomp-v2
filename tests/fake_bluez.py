"""A BlueZ of the test's own, with one Pro Controller 2, for the Linux Bluetooth transport (Linux only).

    python3 tests/fake_bluez.py build/bin/linux-avx2/mtf-recomp-selftest

It starts a private D-Bus daemon, serves the objects of BlueZ that runtime/platform/linux/plat_linux_ble.c uses (names
and signatures from BlueZ's doc/org.bluez.*.rst), and runs the self-test input-switch2-bluez against them: found,
connected, paired, read, vibrated, lost and found again. Needs dbus-daemon and the system Python's dbus and gi modules
(Ubuntu: python3-dbus, python3-gi). doc: docs/dev/reference/switch2-bluetooth.md#how-to-test-it
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

CONFIG = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><listen>unix:path={sock}</listen><auth>EXTERNAL</auth><policy context="default">
<allow user="*"/><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy>
</busconfig>"""
ADAPTER, DEV = "/org/bluez/hci0", "/org/bluez/hci0/dev_C0_DE_00_00_00_01"
SERVICE = DEV + "/service0010"
CHARS = {
    "char0011": "649d4ac9-8eb7-4e6c-af44-1ea54fe5f005",
    "char0014": "c765a961-d9d8-4d36-a20a-5315b111836a",
    "char0018": "ab7de9be-89fe-49ad-828f-118f09df7fd2",
    "char001c": "cc483f51-9258-427d-a939-630c31f72b05",
}
RATE = "679d5510-5a24-4dee-9557-95df80486ecb"
PROPS, OBJECTS = "org.freedesktop.DBus.Properties", "org.freedesktop.DBus.ObjectManager"
IDENTITY, USER_STICK2 = 0x13000, 0x1FC080


def memory(at: int, n: int) -> bytes:
    if at == IDENTITY:
        return (b"\1\0TESTBLUEZ00001".ljust(18, b"\0") + bytes.fromhex("7e056920")).ljust(n, b"\0")
    return b"\xff" * n


def serve() -> None:
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    name = dbus.service.BusName("org.bluez", bus)  # kept while this runs

    def ay(data: bytes):
        return dbus.Array(data, signature="y")

    class Object(dbus.service.Object):
        def __init__(self, path: str, iface: str, props: dict):
            super().__init__(bus, path)
            self.path, self.iface, self.props = path, iface, props

        @dbus.service.signal(PROPS, signature="sa{sv}as")
        def PropertiesChanged(self, iface, changed, invalidated):
            pass

        @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
        def Get(self, iface, key):
            return self.props[key]

        def change(self, **changed):
            self.props.update(changed)
            self.PropertiesChanged(self.iface, dbus.Dictionary(changed, signature="sv"), dbus.Array([], signature="s"))

    class Adapter(Object):
        @dbus.service.method("org.bluez.Adapter1", in_signature="a{sv}")
        def SetDiscoveryFilter(self, options):
            assert options["Transport"] == "le" and options["DuplicateData"]

        @dbus.service.method("org.bluez.Adapter1")
        def StartDiscovery(self):
            GLib.timeout_add(100, device.advertise)

    class Device(Object):
        lives, felt, paired = 0, False, set()

        def advertise(self):
            """In Sync the first time; afterwards calling the PC it was paired with."""
            if self.props["Connected"]:
                return True
            host = bytes.fromhex("2f20b1f389c8") if self.lives else bytes(6)
            data = bytes.fromhex("0100037e056920000100") + host + bytes.fromhex("0f00000000000000")
            self.change(ManufacturerData=dbus.Dictionary({dbus.UInt16(0x0553): ay(data)}, signature="qv"))
            return True

        @dbus.service.method("org.bluez.Device1")
        def Connect(self):
            self.lives += 1
            self.change(Connected=dbus.Boolean(True))
            GLib.timeout_add(250, lambda: self.change(ServicesResolved=dbus.Boolean(True)))

        @dbus.service.method("org.bluez.Device1")
        def Disconnect(self):
            self.lose()

        def lose(self):
            for c in chars.values():
                c.on = False
            if self.props["Connected"]:
                self.change(Connected=dbus.Boolean(False), ServicesResolved=dbus.Boolean(False))

    class Characteristic(Object):
        on = False

        @dbus.service.method("org.bluez.GattCharacteristic1")
        def StartNotify(self):
            self.on = True
            if self is chars["char0018"]:
                assert rate.written == b"\x85\0", "the report rate was not asked for before the reports"
                GLib.timeout_add(15, self.report)

        def notify(self, data: bytes):
            if self.on:
                self.change(Value=ay(data))

        def report(self):
            """A and ZL held, the sticks centred."""
            d = bytearray(63)
            d[4:8] = (1 << 3 | 1 << 23).to_bytes(4, "little")
            d[10:13] = d[13:16] = bytes.fromhex("000880")
            d[0x1F:0x21] = (4000).to_bytes(2, "little")
            self.notify(bytes(d))
            return self.on

        @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="aya{sv}")
        def WriteValue(self, value, options):
            data = bytes(value)
            assert options["type"] == "command"
            if self is chars["char001c"]:
                if len(data) == 33 and data[1] >> 4 == 7 and data[3] | data[4] and not device.felt:
                    device.felt = True
                    print("fake_bluez: vibration felt", flush=True)
                    GLib.timeout_add(50, device.lose)
                return
            cmd, sub, payload = data[0], data[3], data[8:]
            reply = bytes([cmd, 1, 1, sub, 0x10, 0x78, 0, 0])
            if cmd == 2:
                body = memory(int.from_bytes(payload[4:8], "little"), payload[0])
                reply += bytes([payload[0]]) + bytes(7) + body
            if cmd == 0x15:
                device.paired.add(sub)
                if sub == 1:
                    assert payload == b"\0\2" + bytes.fromhex("2f20b1f389c8") * 2, "not this PC's address"
                if sub == 3:
                    assert device.paired == {1, 2, 3, 4}
                    print("fake_bluez: paired", flush=True)
            chars["char0014"].notify(reply.ljust(12, b"\0"))

    class Descriptor(Object):
        written = b""

        @dbus.service.method("org.bluez.GattDescriptor1", in_signature="aya{sv}")
        def WriteValue(self, value, options):
            self.written = bytes(value)

    class Root(dbus.service.Object):
        @dbus.service.method(OBJECTS, out_signature="a{oa{sa{sv}}}")
        def GetManagedObjects(self):
            known = [adapter, device]
            if device.props["ServicesResolved"]:
                known += [*chars.values(), rate]
            return {o.path: {o.iface: dbus.Dictionary(o.props, signature="sv")} for o in known}

    adapter = Adapter(ADAPTER, "org.bluez.Adapter1", {"Address": "C8:89:F3:B1:20:2F"})
    off = {"Connected": dbus.Boolean(False), "ServicesResolved": dbus.Boolean(False)}
    device = Device(DEV, "org.bluez.Device1", {"Address": "C0:DE:00:00:00:01", **off})
    chars = {
        k: Characteristic(f"{SERVICE}/{k}", "org.bluez.GattCharacteristic1", {"UUID": u}) for k, u in CHARS.items()
    }
    rate = Descriptor(f"{SERVICE}/char0018/desc001b", "org.bluez.GattDescriptor1", {"UUID": RATE})
    root = Root(bus, "/")
    print("ready", flush=True)
    GLib.MainLoop().run()
    del name, root


def main() -> int:
    if sys.argv[1:] == ["--serve"]:
        serve()
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        conf, sock = Path(tmp, "bus.conf"), Path(tmp, "bus")
        conf.write_text(CONFIG.format(sock=sock), encoding="utf-8")
        env = {**os.environ, "DBUS_SYSTEM_BUS_ADDRESS": f"unix:path={sock}", "MTF_FAKE_BLUEZ": "1", "MTF_GAMEPADS": "0"}
        daemon = subprocess.Popen(["dbus-daemon", f"--config-file={conf}", "--nofork", "--print-address"],
                                  stdout=subprocess.PIPE)  # fmt: skip
        fake = None
        try:
            daemon.stdout.readline()
            fake = subprocess.Popen([sys.executable, __file__, "--serve"], env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True)  # fmt: skip
            if fake.stdout.readline().strip() != "ready":
                print(fake.stdout.read())
                return 1
            test = [sys.argv[1], "--selftest=input-switch2-bluez", "--timeout", "40", "--config-dir", tmp,
                    "--log-dir", tmp]  # fmt: skip
            r = subprocess.run(test, env=env, capture_output=True, text=True, timeout=60)
        finally:
            for p in (fake, daemon):
                if p:
                    p.terminate()
        said = fake.stdout.read()
        logged = "".join(p.read_text(encoding="utf-8", errors="replace") for p in Path(tmp).glob("selftest-*.log"))
        print("\n".join(line for line in logged.splitlines() if "switch2:" in line or "FAILED" in line))
        print(said)
        whole = r.returncode == 0 and "paired" in said and "vibration felt" in said and "Traceback" not in said
        print("fake_bluez: " + ("ok" if whole else "FAILED"))
        return 0 if whole else 1


if __name__ == "__main__":
    raise SystemExit(main())

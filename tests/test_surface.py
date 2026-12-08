"""Tests of the system-surface survey (tools/survey/surface.py and its sf_code.py, sf_proxies.py, sf_runtime.py) on
made-up inputs: no game copy is read.

What is covered: the NPDM's service list, the names (library of a symbol, interface of a proxy's type name, the
runtime's labels), the HIPC messages the survey reads a command from (CMIF, CMIF in a domain, TIPC), the constant a
thunk loads before its branch, the code walk on a made-up NSO (calls, the SVC wrapper, the request builders), the
runtime's tables and coverage rows as the host's answers, a run's end report, and the versioned table's check.
The emulated part (the request shapes) needs the real SDK's builders and is exercised by the survey's own run, which
compares itself with what real runs reached (docs/dev/reference/system-surface.md#how-to-test-it).

Run: uv run python -m unittest tests.test_surface   (from the repository root, as the gate does)
"""

import struct
import tempfile
import unittest
from pathlib import Path

import _fake
from _load import load

sf_code = load("tools/survey/sf_code.py", "sf_code")
sf_proxies = load("tools/survey/sf_proxies.py", "sf_proxies")
sf_runtime = load("tools/survey/sf_runtime.py", "sf_runtime")
surface = load("tools/survey/surface.py", "surface")

SFCI = 0x49434653


def npdm(names: list[tuple[str, bool]]) -> bytes:
    """A META with an ACI0 whose service access list holds names (name, is a server registration)."""
    sac = b"".join(bytes([(0x80 if server else 0) | (len(n) - 1)]) + n.encode() for n, server in names)
    d = bytearray(0x300)
    d[:4] = b"META"
    struct.pack_into("<II", d, 0x70, 0x100, 0x100)
    d[0x100:0x104] = b"ACI0"
    struct.pack_into("<II", d, 0x100 + 0x28, 0x40, len(sac))
    d[0x140:0x140 + len(sac)] = sac
    return bytes(d)


def cmif(cmd: int, *, raw: bytes = b"", x: int = 0, a: int = 0, pid: bool = False, copy: int = 0,
         domain: bool = False, objects: int = 0, msg_type: int = 4) -> bytes:
    """A HIPC request holding a CMIF message, laid out as the SDK's builders do."""
    body = struct.pack("<IIQ", SFCI, 0, cmd) + raw
    if domain:
        body = struct.pack("<BBHIII", 1, objects, len(body), 7, 0, 0) + body + bytes(4 * objects)
    head = 8 + (4 + (8 if pid else 0) + 4 * copy if pid or copy else 0) + 8 * x + 12 * a
    pad = (-head) % 16
    words = (pad + len(body) + (16 - pad) + 3) // 4
    w0 = msg_type | x << 16 | a << 20
    w1 = words | (1 << 31 if pid or copy else 0)
    out = struct.pack("<II", w0, w1)
    if pid or copy:
        out += struct.pack("<I", (1 if pid else 0) | copy << 1) + (bytes(8) if pid else b"") + bytes(4 * copy)
    out += bytes(8 * x + 12 * a) + bytes(pad) + body
    return out + bytes(0x100 - len(out))


class Names(unittest.TestCase):
    def test_npdm_services(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "main.npdm"
            p.write_bytes(npdm([("fsp-srv", False), ("hid", False), ("own:srv", True), ("time:*", False)]))
            names = surface.npdm_services(p)
            self.assertEqual(names, ["fsp-srv", "hid", "time:*"])        # a server registration is not a client name
            self.assertTrue(surface.allowed("time:u", names))
            self.assertTrue(surface.allowed("hid", names))
            self.assertFalse(surface.allowed("hid:sys", names))
            p.write_bytes(_fake.make_npdm())
            self.assertEqual(surface.npdm_services(p), [])
            p.write_bytes(b"nope" + bytes(0x200))
            with self.assertRaises(SystemExit):
                surface.npdm_services(p)

    def test_library_of(self):
        self.assertEqual(surface.library_of("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm"), "fs")
        self.assertEqual(surface.library_of("_ZNK2nn7friends6Friend7IsValidEv"), "friends")
        self.assertEqual(surface.library_of("memcpy"), "")
        self.assertEqual(surface.library_of("_ZN3foo3barEv"), "")

    def test_interface_of(self):
        name = ("N2nn2sf6detail39ObjectImplFactoryWithStatelessAllocatorINS0_4cmif6client9CmifProxyINS_3nfp6detail"
                "12IUserManagerENS0_4hipc6client6detail13Hipc2ByMethodENS0_21StatelessAllocatorPolicyINS_3nfp6client"
                "13AllocatorTagEEEEES8_E6ObjectE")
        self.assertEqual(sf_proxies.interface_of(name), "nn::nfp::detail::IUserManager")
        self.assertEqual(sf_proxies.interface_of("N2nn2sf4cmif6client9CmifProxyINS0_4hipc6detail12IHipcManagerEXX"),
                         "nn::sf::hipc::detail::IHipcManager")
        self.assertEqual(sf_proxies.interface_of("N2nn2os6detail9SomethingE"), "N2nn2os6detail9SomethingE")

    def test_runtime_label(self):
        f = sf_runtime.interface_of_label
        self.assertEqual(f("acc:u0 (nn::account::IAccountServiceForApplication)"),
                         "nn::account::IAccountServiceForApplication")
        self.assertEqual(f("nn::fssrv::sf::IFile (save)"), "nn::fssrv::sf::IFile")
        self.assertEqual(f("nns::hosbinder::IHOSBinderDriver"), "nns::hosbinder::IHOSBinderDriver")
        self.assertEqual(f("sm:"), "sm:")


class Messages(unittest.TestCase):
    def test_plain(self):
        cmd, sh = sf_proxies.parse_message(cmif(160, raw=bytes(0x18), x=1, pid=True, copy=1))
        self.assertEqual(cmd, 160)
        self.assertEqual((sh.msg_type, sh.in_size, sh.x, sh.a, sh.copy, sh.send_pid, sh.domain),
                         (4, 0x18, 1, 0, 1, True, False))
        self.assertIn("in 0x18", sh.text())
        self.assertIn("pid", sh.text())

    def test_domain(self):
        cmd, sh = sf_proxies.parse_message(cmif(7, raw=bytes(8), a=2, domain=True, objects=1, msg_type=6))
        self.assertEqual(cmd, 7)
        self.assertEqual((sh.msg_type, sh.in_size, sh.a, sh.domain, sh.in_objects), (6, 8, 2, True, 1))

    def test_tipc(self):
        msg = struct.pack("<II", 16 + 1, 2) + bytes(0xF8)          # sm: GetServiceHandle: type 17, two words
        cmd, sh = sf_proxies.parse_message(msg)
        self.assertEqual((cmd, sh.tipc, sh.in_size), (1, True, 8))
        self.assertTrue(sh.text().startswith("TIPC"))

    def test_not_a_request(self):
        cmd, _sh = sf_proxies.parse_message(struct.pack("<II", 4, 8) + bytes(0xF8))
        self.assertIsNone(cmd)


class Words:
    """The part of Code that constant_before reads."""

    def __init__(self, at: int, *ws: int):
        self.at, self.ws = at, ws

    def word(self, a: int) -> int:
        return self.ws[(a - self.at) // 4]


class Constants(unittest.TestCase):
    def test_movz_movk(self):
        code = Words(0x100, 0x52800021,   # mov w1, #1
                     0x528D0A62,          # mov w2, #0x6853
                     0x72A00022,          # movk w2, #1, lsl 16
                     0x14000000)          # b
        self.assertEqual(sf_proxies.constant_before(code, 0x10C, 1, 0x100), 1)
        self.assertEqual(sf_proxies.constant_before(code, 0x10C, 2, 0x100), 0x16853)
        self.assertIsNone(sf_proxies.constant_before(code, 0x10C, 3, 0x100))       # an argument, never written

    def test_moves_and_bitmasks(self):
        code = Words(0x100, 0x52800C83,   # mov w3, #100
                     0x2A0303E1,          # mov w1, w3
                     0x320003E2,          # orr w2, wzr, #1
                     0x2A1F03E4,          # mov w4, wzr
                     0x14000000)
        self.assertEqual(sf_proxies.constant_before(code, 0x110, 1, 0x100), 100)
        self.assertEqual(sf_proxies.constant_before(code, 0x110, 2, 0x100), 1)
        self.assertEqual(sf_proxies.constant_before(code, 0x110, 4, 0x100), 0)

    def test_unknown_writer_stops(self):
        code = Words(0x100, 0x52800021,   # mov w1, #1
                     0xB9400001,          # ldr w1, [x0]
                     0x14000000)
        self.assertIsNone(sf_proxies.constant_before(code, 0x108, 1, 0x100))

    def test_bitmask(self):
        self.assertEqual(sf_proxies.decode_bitmask(0, 0, 0, 32), 0x1)
        self.assertEqual(sf_proxies.decode_bitmask(0, 0, 7, 32), 0xFF)
        self.assertEqual(sf_proxies.decode_bitmask(0, 8, 7, 32), 0xFF000000)
        self.assertIsNone(sf_proxies.decode_bitmask(0, 0, 0x3F, 32))


# sdk's code at 0x600. foo (exported) calls the builder at 0x620; the builder writes `SFCI` and calls the send helper
# at 0x640, which calls the SVC wrapper at 0x660; a second sender at 0x680 calls the helper without the constant.
CODE = _fake.words(
    0xA9BF7BFD,  # 600 stp x29, x30, [sp, #-16]!
    0x94000007,  # 604 bl 0x620
    0x9400001E,  # 608 bl 0x680
    0xA8C17BFD,  # 60c ldp x29, x30, [sp], #16
    0xD65F03C0,  # 610 ret
    0xD503201F, 0xD503201F, 0xD503201F,
    0xA9BF7BFD,  # 620 stp x29, x30, [sp, #-16]!
    0x5288CA68,  # 624 mov w8, #0x4653
    0x72A92868,  # 628 movk w8, #0x4943, lsl 16
    0x94000005,  # 62c bl 0x640
    0xA8C17BFD,  # 630 ldp x29, x30, [sp], #16
    0xD65F03C0,  # 634 ret
    0xD503201F, 0xD503201F,
    0xA9BF7BFD,  # 640 stp x29, x30, [sp, #-16]!
    0x94000007,  # 644 bl 0x660
    0xA8C17BFD,  # 648 ldp x29, x30, [sp], #16
    0xD65F03C0,  # 64c ret
    0xD503201F, 0xD503201F, 0xD503201F, 0xD503201F,
    0xD4000421,  # 660 svc 0x21
    0xD65F03C0,  # 664 ret
    0xD503201F, 0xD503201F, 0xD503201F, 0xD503201F, 0xD503201F, 0xD503201F,
    0xA9BF7BFD,  # 680 stp x29, x30, [sp, #-16]!
    0x97FFFFEF,  # 684 bl 0x640
    0xA8C17BFD,  # 688 ldp x29, x30, [sp], #16
    0xD65F03C0,  # 68c ret
)


class Walk(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        path = Path(self.tmp.name) / "sdk"
        path.write_bytes(_fake.make_nso(_fake.SDK_ID, code=CODE, code_at=0x600))
        self.code = sf_code.Code.load(path, "sdk")

    def test_calls(self):
        c = self.code
        self.assertEqual(c.exports["foo"], 0x600)
        self.assertIn("bar", c.imports)
        self.assertEqual(c.calls[0x600], {0x620, 0x680})
        self.assertEqual(c.calls[0x620], {0x640})
        self.assertEqual(c.func_of(0x62C), 0x620)
        fns, _data = c.reach([0x620])
        self.assertEqual(fns, {0x620, 0x640, 0x660})
        fns, _data = c.reach([0x600], stop=lambda f: f == 0x640)
        self.assertNotIn(0x660, fns)
        self.assertIn(0x680, fns)

    def test_senders(self):
        c = self.code
        self.assertEqual(sf_proxies.svc_wrappers(c), {0x21: 0x660})
        # the builder by its constant, the other by calling the send helper; the helper and the wrapper are not
        self.assertEqual(sf_proxies.find_builders(c), [0x620, 0x680])
        self.assertEqual(sf_proxies.find_proxies(c), [])
        proxies, shapes = sf_proxies.survey(c, emulate=False)
        self.assertEqual((proxies, shapes), ([], {}))


RUNTIME_C = """
static const IpcCommand ACC_CMDS[] = {
    {0, "GetUserCount", acc_count},
    {5, "GetProfile", acc_profile},
};
static const IpcInterface ACC = {"acc:u0 (nn::account::IAccountServiceForApplication)", ACC_CMDS, COUNT(ACC_CMDS), 0};
static const IpcCommand AOC_CMDS[] = {{2, "CountAddOnContent", aoc_count}};
static const IpcInterface AOC = {"nn::aoc::IAddOnContentManager", AOC_CMDS, COUNT(AOC_CMDS), 0};
void services_register(void) {
    ipc_service_register("acc:u0", acc_open);
    ipc_service_register("aoc:u", aoc_open);
    ipc_service_register_iface("ectx:aw", &ECTX);
}
"""
COVERAGE = "\t".join(["symbol", "kind", "namespace", "state", "where", "test", "note"]) + "\n" + "\n".join(
    "\t".join(r) for r in [
        ("nn::account::IAccountServiceForApplication#0", "ipc", "acc:u0", "service", "runtime/x.c", "runtime/t.c",
         "GetUserCount"),
        ("svcSendSyncRequest", "svc", "svc 0x21", "kernel", "runtime/k.c", "", ""),
        ("svcCreatePort", "svc", "svc 0x70", "todo", "", "", ""),
        ("memcpy", "import", "C", "todo", "", "", ""),
    ]) + "\n"
LOG = """[  0.1] T1 ipc: first acc:u0 (nn::account::IAccountServiceForApplication) cmd 5 GetProfile
[  0.2] T1 ipc: first auddmg:u (nn::audio::devmgr::IUserSessionManager) cmd 2 (close)
[  8.1] T1 svc report: 2 distinct SVCs reached, in first-reached order:
[  8.1] T1 svc report: 0x21 SendSyncRequest                3395
[  8.1] T1 ipc report: 2 distinct commands reached, in first-reached order:
[  8.1] T1 ipc report: acc:u0 (nn::account::IAccountServiceForApplication)   0 GetUserCount                       3
[  8.1] T1 ipc report: nn::aoc::IAddOnContentManager                         2 CountAddOnContent (our name)       1
"""


def tree(tmp: str) -> Path:
    root = Path(tmp)
    (root / "runtime" / "sdk" / "services").mkdir(parents=True)
    (root / "runtime" / "sdk" / "services" / "x.c").write_text(RUNTIME_C, encoding="utf-8")
    (root / "runtime" / "tests").mkdir()
    (root / "runtime" / "tests" / "t.c").write_text('ipc_service_register("test:x", f);\n', encoding="utf-8")
    (root / "docs").mkdir()
    (root / "docs" / "coverage.tsv").write_text(COVERAGE, encoding="utf-8")
    (root / "logs").mkdir()
    (root / "logs" / "boot-1.log").write_text(LOG, encoding="utf-8")
    (root / "logs" / "selftest-1.log").write_text(LOG.replace("cmd 5", "cmd 77"), encoding="utf-8")
    return root


def rows() -> list[dict[str, str]]:
    def row(service, iface, cmd, game):
        return {"service": service, "interface": iface, "command": str(cmd), "name": "", "request": "type 4, in 0x0",
                "game": game, "host": ""}
    return [row("acc:u0", "nn::account::IAccountServiceForApplication", 0, "yes"),
            row("acc:u0", "nn::account::IAccountServiceForApplication", 5, "yes"),
            row("acc:u0", "nn::account::IAccountServiceForApplication", 6, "open"),
            row("aoc:u", "nn::aocsrv::detail::IAddOnContentManager", 2, "indirect"),
            row("nfp:user", "nn::nfp::detail::IUser", 0, "yes")]


class Host(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = tree(self.tmp.name)

    def test_read(self):
        host = sf_runtime.Host.read(self.root)
        self.assertEqual(host.services, {"acc:u0": False, "aoc:u": False, "ectx:aw": True})   # tests' services aside
        self.assertEqual(host.svcs, {0x21: ("svcSendSyncRequest", "kernel"), 0x70: ("svcCreatePort", "todo")})
        self.assertIn("memcpy", host.import_rows)
        a = host.commands[("nn::account::IAccountServiceForApplication", 0)]
        self.assertTrue(a.tested and a.table and a.row)
        b = host.commands[("nn::account::IAccountServiceForApplication", 5)]
        self.assertTrue(b.table and not b.tested)

    def test_states(self):
        table = rows()
        surface.apply_host(sf_runtime.Host.read(self.root), table)
        self.assertEqual([r["host"] for r in table],
                         ["tested", "answered", "missing: no command", "answered", "missing: no service"])
        # the runtime's shorter label is the SDK's interface when the last component names only one
        self.assertEqual(table[3]["name"], "CountAddOnContent")

    def test_reports(self):
        rep = sf_runtime.read_reports(self.root / "logs")
        self.assertEqual(rep.runs, 1)                                              # the self-test's log is not a run
        self.assertEqual(rep.svc, {0x21: (3395, "boot-1.log")})
        self.assertEqual(rep.ipc[("nn::account::IAccountServiceForApplication", 0)], (3, "GetUserCount", "boot-1.log"))
        self.assertEqual(rep.ipc[("nn::account::IAccountServiceForApplication", 5)][0], 1)   # only a `first` line
        self.assertIn(("nn::aoc::IAddOnContentManager", 2), rep.ipc)
        self.assertNotIn(("nn::audio::devmgr::IUserSessionManager", 2), rep.ipc)   # a close is not a command
        self.assertEqual(sf_runtime.read_reports(self.root / "nothing").runs, 0)

    def test_check_table(self):
        path = self.root / "docs" / "system-surface.tsv"
        self.assertTrue(surface.check_table(self.root, path))                      # missing
        table = rows()
        surface.apply_host(sf_runtime.Host.read(self.root), table)
        path.write_text(surface.table_text(table), encoding="utf-8", newline="\n")
        self.assertEqual(surface.check_table(self.root, path), [])
        self.assertEqual(surface.read_table(path), table)
        # the runtime gains a command: the table is stale until its host columns are refreshed
        src = self.root / "runtime" / "sdk" / "services" / "x.c"
        src.write_text(RUNTIME_C.replace('{5, "GetProfile", acc_profile},',
                                         '{5, "GetProfile", acc_profile}, {6, "GetProfileDigest", f},'),
                       encoding="utf-8")
        errors = surface.check_table(self.root, path)
        self.assertTrue(any("--refresh-host" in e for e in errors))
        self.assertTrue(any("IAccountServiceForApplication 6" in e for e in errors))
        # a value outside the vocabulary
        table[0]["game"] = "perhaps"
        path.write_text(surface.table_text(table), encoding="utf-8", newline="\n")
        self.assertTrue(any("vocabulary" in e for e in surface.check_table(self.root, path)))


if __name__ == "__main__":
    unittest.main()

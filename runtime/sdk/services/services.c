// Every service this host implements, by the name sm hands out. doc: docs/dev/reference/services.md
#include "services.h"

// Services the boot opens whose commands it has not reached yet: a session opens as on the console (domains and
// control requests work), and the first command sent is a fatal error naming it, until its service file exists.
#define OPEN_ONLY(var, label) static const IpcInterface var = {label, NULL, 0, 0, 0, NULL};
OPEN_ONLY(ECTX_AW, "ectx:aw (nn::err::context::IWriterForApplication)")

void services_register_all(void) {
    ipc_service_register("acc:u0", acc_u0_new);
    ipc_service_register("aoc:u", aoc_u_new);
    ipc_service_register("aud:u", aud_u_new);
    ipc_service_register("auddmg:u", auddmg_u_new);
    ipc_service_register("appletOE", applet_oe_new);
    ipc_service_register_iface("ectx:aw", &ECTX_AW);
    ipc_service_register("friend:u", friend_u_new);
    ipc_service_register("fsp-srv", fsp_srv_new);
    ipc_service_register("hid", hid_new);
    ipc_service_register("ldr:ro", ldr_ro_new);
    ipc_service_register("lm", lm_new);
    ipc_service_register("nfp:user", nfp_user_new);
    ipc_service_register("pctl", pctl_new);
    ipc_service_register("pl:u", pl_u_new);
    ipc_service_register("prepo:u", prepo_u_new);
    ipc_service_register("time:u", time_u_new);
}

// Every service this host implements, by the name sm hands out. doc: docs/dev/reference/services.md
#include "services.h"

int services_net_session_active(void) { return 0; }   // no accepted internet request or ldn session (services.h)

void services_register_all(void) {
    ipc_service_register("acc:u0", acc_u0_new);
    ipc_service_register("aoc:u", aoc_u_new);
    ipc_service_register("aud:u", aud_u_new);
    ipc_service_register("auddmg:u", auddmg_u_new);
    ipc_service_register("appletOE", applet_oe_new);
    ipc_service_register("csrng", csrng_new);
    ipc_service_register("ectx:aw", ectx_aw_new);
    ipc_service_register("friend:u", friend_u_new);
    ipc_service_register("fsp-srv", fsp_srv_new);
    ipc_service_register("hid", hid_new);
    ipc_service_register("ldr:ro", ldr_ro_new);
    ipc_service_register("lm", lm_new);
    ipc_service_register("bsd:u", bsd_u_new);
    ipc_service_register("nifm:u", nifm_u_new);
    ipc_service_register("ntc", ntc_new);
    ipc_service_register("sfdnsres", sfdnsres_new);
    ipc_service_register("ssl", ssl_new);
    ipc_service_register("nfp:user", nfp_user_new);
    ipc_service_register("nsd:u", nsd_u_new);
    ipc_service_register("pctl", pctl_new);
    ipc_service_register("pl:u", pl_u_new);
    ipc_service_register("prepo:u", prepo_u_new);
    ipc_service_register("set", set_new);
    ipc_service_register("time:u", time_u_new);
}

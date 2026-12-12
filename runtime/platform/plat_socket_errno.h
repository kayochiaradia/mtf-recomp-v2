// The one table from host socket errors to the console's errno values (Linux numbering: switchbrew "Sockets
// services" says bsd:u's errno macros come from Linux). Included by the two operating systems' socket files, which
// define HOST_ERR(name) as the host's constant (WSAE<name> or E<name>; the rows give the name without its E, so a
// macro of the C library cannot expand it first) before including it.
// doc: docs/dev/reference/network.md#errno
#pragma once
#define PLAT_SOCKET_ERRNO_ROWS(X) \
    X(INTR, 4) X(BADF, 9) X(ACCES, 13) X(FAULT, 14) X(INVAL, 22) X(MFILE, 24) X(WOULDBLOCK, 11) \
    X(NOTSOCK, 88) X(DESTADDRREQ, 89) X(MSGSIZE, 90) X(PROTOTYPE, 91) X(NOPROTOOPT, 92) \
    X(PROTONOSUPPORT, 93) X(SOCKTNOSUPPORT, 94) X(OPNOTSUPP, 95) X(AFNOSUPPORT, 97) X(ADDRINUSE, 98) \
    X(ADDRNOTAVAIL, 99) X(NETDOWN, 100) X(NETUNREACH, 101) X(NETRESET, 102) X(CONNABORTED, 103) \
    X(CONNRESET, 104) X(NOBUFS, 105) X(ISCONN, 106) X(NOTCONN, 107) X(SHUTDOWN, 108) X(TIMEDOUT, 110) \
    X(CONNREFUSED, 111) X(HOSTUNREACH, 113) X(ALREADY, 114) X(INPROGRESS, 115)

// Console errno for a host error code; 0 stays 0 and an unlisted code is 5 (EIO). EPIPE, ENOMEM and EPERM exist only
// in the Linux table (Winsock has no such codes).
#define PLAT_SOCKET_ERRNO_ROW(name, guest) {HOST_ERR(name), guest},

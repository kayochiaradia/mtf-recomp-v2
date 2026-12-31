// Horizon result codes the kernel and memory SVCs return: (description << 9) | module, module 1 = kernel.
// Names follow Atmosphère's svc::Result* (libvapours/include/vapours/results/svc_results.hpp). doc:
// docs/dev/reference/kernel.md#results
#pragma once

#define R_OK 0u
#define R_KERNEL(desc) (((desc) << 9) | 1u)
#define R_OUT_OF_SESSIONS R_KERNEL(7)          // 0xe01
#define R_INVALID_ARGUMENT R_KERNEL(14)        // 0x1c01
#define R_NOT_IMPLEMENTED R_KERNEL(33)         // 0x4201
#define R_INVALID_SIZE R_KERNEL(101)           // 0xca01
#define R_INVALID_ADDRESS R_KERNEL(102)        // 0xcc01
#define R_OUT_OF_RESOURCE R_KERNEL(103)        // 0xce01
#define R_OUT_OF_MEMORY R_KERNEL(104)          // 0xd001
#define R_OUT_OF_HANDLES R_KERNEL(105)         // 0xd201
#define R_INVALID_CURRENT_MEMORY R_KERNEL(106) // 0xd401
#define R_INVALID_NEW_PERMISSION R_KERNEL(108) // 0xd801
#define R_INVALID_MEMORY_REGION R_KERNEL(110)  // 0xdc01
#define R_INVALID_PRIORITY R_KERNEL(112)       // 0xe001
#define R_INVALID_CORE_ID R_KERNEL(113)        // 0xe201
#define R_INVALID_HANDLE R_KERNEL(114)         // 0xe401
#define R_INVALID_POINTER R_KERNEL(115)        // 0xe601
#define R_INVALID_COMBINATION R_KERNEL(116)    // 0xe801
#define R_TIMED_OUT R_KERNEL(117)              // 0xea01
#define R_CANCELLED R_KERNEL(118)              // 0xec01
#define R_OUT_OF_RANGE R_KERNEL(119)           // 0xee01
#define R_INVALID_ENUM_VALUE R_KERNEL(120)     // 0xf001
#define R_NOT_FOUND R_KERNEL(121)              // 0xf201
#define R_BUSY R_KERNEL(122)                   // 0xf401
#define R_SESSION_CLOSED R_KERNEL(123)         // 0xf601
#define R_INVALID_STATE R_KERNEL(125)          // 0xfa01
#define R_PORT_CLOSED R_KERNEL(131)            // 0x10601
#define R_LIMIT_REACHED R_KERNEL(132)          // 0x10801

// The result modules of the services the host answers (switchbrew "Error codes"); each service file names its own
// descriptions. doc: docs/dev/reference/services.md#results
#define R_MODULE(mod, desc) ((uint32_t)(mod) | (uint32_t)(desc) << 9)
#define R_FS(d) R_MODULE(2, d)
#define R_RO(d) R_MODULE(22, d)
#define R_ACCOUNT(d) R_MODULE(124, d)
#define R_AM(d) R_MODULE(128, d)
#define R_HID(d) R_MODULE(202, d)
// Ours: GameShare is not here (ov_streamplay.c), in nn::streamplay's own module (287), which applet_error.c explains.
#define STREAMPLAY_UNAVAILABLE R_MODULE(287, 1)

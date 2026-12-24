/* lc_10_9.h -- every load command the OS X 10.9 SDK's <mach-o/loader.h> defines (MacOSX10.9.sdk/usr/include/
 * mach-o/loader.h, LC_SEGMENT through LC_LINKER_OPTION), by value. A required one (LC_REQ_DYLD set) that is not here
 * is one 10.9's dyld does not know. */
#ifndef DRYDOCK_VERDICT_LC_10_9_H
#define DRYDOCK_VERDICT_LC_10_9_H

#include <stdint.h>

#define VD_LC_REQ_DYLD 0x80000000u

static const uint32_t VD_LC_10_9[] = {
    0x1,  0x2,  0x3,  0x4,  0x5,  0x6,  0x7,  0x8,  0x9,  0xa,  0xb,  0xc,  0xd,  0xe,  0xf,  0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18 | VD_LC_REQ_DYLD,  /* LC_LOAD_WEAK_DYLIB */
    0x19, 0x1a, 0x1b,
    0x1c | VD_LC_REQ_DYLD,  /* LC_RPATH */
    0x1d, 0x1e,
    0x1f | VD_LC_REQ_DYLD,  /* LC_REEXPORT_DYLIB */
    0x20, 0x21, 0x22,
    0x22 | VD_LC_REQ_DYLD,  /* LC_DYLD_INFO_ONLY */
    0x23 | VD_LC_REQ_DYLD,  /* LC_LOAD_UPWARD_DYLIB */
    0x24, 0x25, 0x26, 0x27,
    0x28 | VD_LC_REQ_DYLD,  /* LC_MAIN */
    0x29, 0x2a, 0x2b, 0x2c, 0x2d,
};

#endif

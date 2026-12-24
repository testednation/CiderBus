#ifndef IDEVICE_WDK_SYNTAX_SHIM_INITGUID_H
#define IDEVICE_WDK_SYNTAX_SHIM_INITGUID_H

#include "ntddk.h"

#define DEFINE_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
    static const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }

#endif

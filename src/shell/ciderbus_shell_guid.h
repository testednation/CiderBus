/**
 * @file ciderbus_shell_guid.h
 * @brief Shared COM CLSID and registry constants for the CiderBus Windows Explorer
 *        Shell Namespace Extension (CiderBusShell.dll).
 */

#ifndef CIDERBUS_SHELL_GUID_H
#define CIDERBUS_SHELL_GUID_H

#ifdef _WIN32
#include <guiddef.h>

/* {C1DE8B05-1200-4A77-9E41-55A8B3C50001} */
static const GUID CLSID_CiderBusShellFolder = {
    0xC1DE8B05u, 0x1200u, 0x4A77u,
    { 0x9Eu, 0x41u, 0x55u, 0xA8u, 0xB3u, 0xC5u, 0x00u, 0x01u }
};

#define CIDERBUS_SHELL_CLSID_STR  "{C1DE8B05-1200-4A77-9E41-55A8B3C50001}"
#define CIDERBUS_SHELL_NAME       "CiderBus Apple Devices"
#define CIDERBUS_SHELL_REG_KEY    "Software\\CiderBus"
#endif

#endif /* CIDERBUS_SHELL_GUID_H */

/*
 * Pure C11 translation unit verifying that all public C headers compile
 * cleanly under strict C11 (-Wall -Wextra -Werror) and link cleanly.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "idevice/idevice_driver.h"
#include "idevice/idevice_ioctl.h"
#include "idevice/idevice_usb_ids.h"

int main(void) {
    idevice_serial_meta_t meta;
    assert(idevice_parse_serial_string(
               "CPID:8101 ECID:00123456789ABCDE SRTG:[iBoot-5281]", &meta) == IDEVICE_OK);
    assert(meta.has_cpid == 1 && meta.cpid == 0x8101u);
    assert(meta.has_ecid == 1 && meta.ecid == 0x00123456789ABCDEULL);
    assert(strcmp(meta.srtg, "iBoot-5281") == 0);

    assert(strcmp(idevice_mode_str(IDEVICE_MODE_NORMAL), "Normal (USBMux)") == 0);
    assert(strcmp(idevice_status_str(IDEVICE_OK), "OK") == 0);

    /* Ensure shared IOCTL structures & codes are valid in pure C11 */
    assert(IOCTL_IDEVICE_GET_DEVICE_INFO != 0);
    assert(sizeof(idevice_ioctl_device_info_t) > 256);

    /* Ensure default context creation & destruction succeed cleanly from C */
    idevice_context_t* ctx = NULL;
    assert(idevice_context_create(&ctx) == IDEVICE_OK);
    assert(ctx != NULL);
    idevice_context_destroy(ctx);

    printf("test_c11_header PASSED\n");
    return 0;
}

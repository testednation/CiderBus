#include <cassert>
#include <iostream>
#include <string>

#include "idevice/idevice_driver.hpp"

int main() {
    // 1. VID / PID classification
    assert(idevice_mode_from_pid(IDEVICE_APPLE_VID, IDEVICE_PID_IOS_COMPOSITE) == IDEVICE_MODE_NORMAL);
    assert(idevice_mode_from_pid(IDEVICE_APPLE_VID, IDEVICE_PID_IPHONE_1G)     == IDEVICE_MODE_NORMAL);
    assert(idevice_mode_from_pid(IDEVICE_APPLE_VID, IDEVICE_PID_RECOVERY_V2)   == IDEVICE_MODE_RECOVERY);
    assert(idevice_mode_from_pid(IDEVICE_APPLE_VID, IDEVICE_PID_DFU)           == IDEVICE_MODE_DFU);
    assert(idevice_mode_from_pid(IDEVICE_APPLE_VID, IDEVICE_PID_WTF)           == IDEVICE_MODE_WTF);
    assert(idevice_mode_from_pid(0x1234, IDEVICE_PID_IOS_COMPOSITE)            == IDEVICE_MODE_UNKNOWN);
    assert(!idevice_is_apple_mobile_device(0x05AC, 0x024F)); // Apple keyboard, not iDevice

    // 2. Modern 24-hex USB serial -> canonical 8-16 UDID
    auto m1 = idevice::SerialMetadata::parse("00008110001A2B3C4D5E6F7A");
    assert(m1.udid == "00008110-001A2B3C4D5E6F7A");
    assert(!m1.ecid.has_value());

    // 3. Legacy 40-hex UDID
    auto m2 = idevice::SerialMetadata::parse("0123456789abcdef0123456789abcdef01234567");
    assert(m2.udid == "0123456789abcdef0123456789abcdef01234567");

    // 4. DFU / Recovery iSerialNumber key-value metadata
    auto m3 = idevice::SerialMetadata::parse(
        "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:001A2B3C4D5E6F7A IBFL:3C "
        "SRTG:[iBoot-6338.0.0.200.19] SRNM:[F2LXYZ1234] NONC:AABBCCDD");
    assert(m3.cpid && *m3.cpid == 0x8110u);
    assert(m3.cprv && *m3.cprv == 0x10u);
    assert(m3.cpfm && *m3.cpfm == 0x03u);
    assert(m3.scep && *m3.scep == 0x01u);
    assert(m3.bdid && *m3.bdid == 0x0Cu);
    assert(m3.ecid && *m3.ecid == 0x001A2B3C4D5E6F7AULL);
    assert(m3.ibfl && *m3.ibfl == 0x3Cu);
    assert(m3.srtg == "iBoot-6338.0.0.200.19");
    assert(m3.srnm == "F2LXYZ1234");
    assert(m3.nonc == "AABBCCDD");

    std::cout << "test_usb_ids_and_serial PASSED\n";
    return 0;
}

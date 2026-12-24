#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "protocol/dfu.hpp"
#include "protocol/recovery.hpp"
#include "transport/mock_transport.hpp"

static void test_recovery_mode() {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    idevice::MockDeviceConfig cfg;
    cfg.device_id  = 20;
    cfg.product_id = IDEVICE_PID_RECOVERY_V2;
    cfg.serial     = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:0000111122223333";
    cfg.recovery_env["auto-boot"]     = "false";
    cfg.recovery_env["build-version"] = "iBoot-8419.80.7";
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);
    idevice_status_t err = IDEVICE_OK;
    auto rec = ctx->open_recovery(20, &err);
    assert(rec != nullptr && err == IDEVICE_OK);

    // Read existing iBoot env variable
    std::string val;
    assert(rec->getenv("build-version", val) == IDEVICE_OK);
    assert(val == "iBoot-8419.80.7");

    // Upload 80 KiB image buffer across multiple 32 KiB USB bulk chunks
    std::vector<uint8_t> image(80 * 1024);
    for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>((i * 7) & 0xFFu);

    size_t last_sent = 0;
    int progress_calls = 0;
    assert(rec->send_buffer(image, [&](size_t sent, size_t total) {
        assert(total == image.size());
        assert(sent > last_sent);
        last_sent = sent;
        progress_calls++;
    }) == IDEVICE_OK);
    assert(last_sent == image.size());
    assert(progress_calls >= 3);

    // Exit recovery (setenv auto-boot true -> saveenv -> reboot)
    assert(rec->exit_recovery() == IDEVICE_OK);

    auto stats = mock->telemetry(20);
    assert(stats->recovery_uploaded_image == image);
    assert(stats->recovery_commands.size() >= 4);
    assert(stats->recovery_commands[stats->recovery_commands.size() - 3] == "setenv auto-boot true");
    assert(stats->recovery_commands[stats->recovery_commands.size() - 2] == "saveenv");
    assert(stats->recovery_commands[stats->recovery_commands.size() - 1] == "reboot");
}

static void test_dfu_mode() {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    idevice::MockDeviceConfig cfg;
    cfg.device_id          = 30;
    cfg.product_id         = IDEVICE_PID_DFU;
    cfg.serial             = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:0000111122223333 SRTG:[iBoot-6338]";
    cfg.dfu_start_in_error = true; // Verify automatic CLRSTATUS recovery!
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);
    idevice_status_t err = IDEVICE_OK;
    auto dfu = ctx->open_dfu(30, &err);
    assert(dfu != nullptr && err == IDEVICE_OK);

    // Confirm initial DFU_ERROR state
    uint8_t state = 0;
    assert(dfu->get_state(state) == IDEVICE_OK);
    assert(state == idevice::dfu_state::DFU_ERROR);

    // Upload 10,000-byte signed iBSS image (5 DFU packets: 4x2048 + 1x1808 + ZLP manifest)
    std::vector<uint8_t> ibss(10000);
    for (size_t i = 0; i < ibss.size(); ++i) ibss[i] = static_cast<uint8_t>((i * 13 + 5) & 0xFFu);

    size_t final_sent = 0;
    assert(dfu->send_image(ibss, [&](size_t sent, size_t total) {
        assert(total == ibss.size());
        final_sent = sent;
    }) == IDEVICE_OK);
    assert(final_sent == ibss.size());

    auto stats = mock->telemetry(30);
    assert(stats->dfu_uploaded_image == ibss);
    assert(stats->dfu_blocks_received == 5);
    assert(stats->dfu_manifest_completed);

    // Test DFU_ABORT
    assert(dfu->abort() == IDEVICE_OK);
    assert(stats->dfu_aborted);
}

int main() {
    test_recovery_mode();
    test_dfu_mode();
    std::cout << "test_recovery_dfu PASSED\n";
    return 0;
}

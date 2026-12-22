// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "RfidUidCodec.hpp"
#include "UsbAcmRfidReader.hpp"

#include <atomic>
#include <string>
#include <thread>

namespace greenup::rfid {

/// Configuration for the Legrand V01 Wiegand-34 GPIO reader (`BCM GPIO 17 / 18` via `libgpiod`).
struct WiegandGpioConfig {
    std::string gpio_chip{"gpiochip0"};
    int d0_gpio{17};
    int d1_gpio{18};
    bool reverse_uid_bytes{true};
    int debounce_ms{2000};
    int frame_timeout_ms{10}; ///< Inter-frame timeout in milliseconds (10 ms)
};

/// Background `libgpiod` falling-edge Wiegand-34 reader for Legrand V01 RFID hardware.
class WiegandGpioReader {
public:
    WiegandGpioReader(WiegandGpioConfig config, UidCallback on_uid, StatusCallback on_status = {});
    ~WiegandGpioReader();

    WiegandGpioReader(const WiegandGpioReader&) = delete;
    WiegandGpioReader& operator=(const WiegandGpioReader&) = delete;

    /// Returns true if `libgpiod` support is compiled in and `gpio_chip` can be opened.
    static bool probe_chip(const std::string& gpio_chip);

    void start();
    void stop();

    bool is_active() const {
        return active_.load();
    }

private:
    void run_loop();

    WiegandGpioConfig config_;
    UidCallback on_uid_;
    StatusCallback on_status_;
    RfidDebouncer debouncer_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> active_{false};
    std::thread thread_;
};

} // namespace greenup::rfid

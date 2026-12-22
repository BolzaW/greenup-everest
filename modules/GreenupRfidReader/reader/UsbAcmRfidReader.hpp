// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "RfidUidCodec.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace greenup::rfid {

/// Callback invoked whenever a valid RFID UID is read.
using UidCallback = std::function<void(const std::string& uid)>;

/// Optional status/log callback (`is_error == true` for errors/warnings).
using StatusCallback = std::function<void(bool is_error, const std::string& message)>;

/// Configuration for the Legrand V02 USB CDC RFID reader (`/dev/ttyACM0`, `9600 8N1`).
struct UsbAcmConfig {
    std::string serial_port{"/dev/ttyACM0"};
    int baud_rate{9600};
    int debounce_ms{2000};
    int reconnect_delay_ms{2000};
};

/// Background POSIX `termios` reader for Legrand V02 USB CDC RFID readers.
/// Gracefully handles missing or unplugged `/dev/ttyACM0` without crashing or log flooding.
class UsbAcmRfidReader {
public:
    UsbAcmRfidReader(UsbAcmConfig config, UidCallback on_uid, StatusCallback on_status = {});
    ~UsbAcmRfidReader();

    UsbAcmRfidReader(const UsbAcmRfidReader&) = delete;
    UsbAcmRfidReader& operator=(const UsbAcmRfidReader&) = delete;

    /// Returns true if `serial_port` currently exists and can be opened.
    static bool probe_device(const std::string& serial_port);

    void start();
    void stop();

    bool is_connected() const {
        return connected_.load();
    }

private:
    void run_loop();
    int open_port() const;

    UsbAcmConfig config_;
    UidCallback on_uid_;
    StatusCallback on_status_;
    RfidDebouncer debouncer_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> connected_{false};
    std::thread thread_;
};

} // namespace greenup::rfid

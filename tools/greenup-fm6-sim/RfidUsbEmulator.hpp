// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "PtyDevice.hpp"

#include <string>

namespace greenup::sim {

/// Virtual Legrand V02 USB CDC RFID reader (`/dev/ttyACM0`, 9600 8N1 ASCII hex + `\r\n`).
class RfidUsbEmulator {
public:
    explicit RfidUsbEmulator(std::string symlink_path = "");

    bool start();
    void stop();
    bool is_attached() const {
        return pty_.is_attached();
    }
    std::string device_path() const {
        return pty_.device_path();
    }

    /// Emits a badge UID line (`<UID>\r\n`) on the virtual USB CDC port.
    bool swipe_badge(const std::string& uid);

private:
    PtyDevice pty_;
};

} // namespace greenup::sim

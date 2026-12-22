// SPDX-License-Identifier: Apache-2.0

#include "RfidUsbEmulator.hpp"

namespace greenup::sim {

RfidUsbEmulator::RfidUsbEmulator(std::string symlink_path) : pty_(std::move(symlink_path)) {
}

bool RfidUsbEmulator::start() {
    return pty_.attach();
}

void RfidUsbEmulator::stop() {
    pty_.drop();
}

bool RfidUsbEmulator::swipe_badge(const std::string& uid) {
    if (uid.empty()) {
        return false;
    }
    return pty_.write_line(uid);
}

} // namespace greenup::sim

// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Fm6BoardEngine.hpp"
#include "PtyDevice.hpp"

#include <atomic>
#include <string>
#include <thread>

namespace greenup::sim {

/// Runs an `Fm6BoardEngine` bound to a `PtyDevice` in a dedicated non-blocking poll/tick thread.
class BoardWorker {
public:
    BoardWorker(BoardConfig config, std::string symlink_path);
    ~BoardWorker();

    BoardWorker(const BoardWorker&) = delete;
    BoardWorker& operator=(const BoardWorker&) = delete;

    bool start();
    void stop();

    void usb_drop();
    bool usb_attach();

    Fm6BoardEngine& engine() {
        return engine_;
    }
    const Fm6BoardEngine& engine() const {
        return engine_;
    }
    std::string device_path() const {
        return pty_.device_path();
    }
    bool is_attached() const {
        return pty_.is_attached();
    }

private:
    void run_loop();

    Fm6BoardEngine engine_;
    PtyDevice pty_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace greenup::sim

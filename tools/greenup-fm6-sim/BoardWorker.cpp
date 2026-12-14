// SPDX-License-Identifier: Apache-2.0

#include "BoardWorker.hpp"

#include <chrono>

namespace greenup::sim {

BoardWorker::BoardWorker(BoardConfig config, std::string symlink_path)
    : engine_(std::move(config)), pty_(std::move(symlink_path)) {
    engine_.set_callbacks(
        [this](const std::string& line) {
            pty_.write_line(line);
        },
        [this](const uint8_t* data, size_t len) {
            pty_.write_raw(data, len);
        });
}

BoardWorker::~BoardWorker() {
    stop();
}

bool BoardWorker::start() {
    if (running_.exchange(true)) {
        return true;
    }
    if (!pty_.attach()) {
        running_.store(false);
        return false;
    }
    engine_.set_usb_attached(true);
    thread_ = std::thread(&BoardWorker::run_loop, this);
    return true;
}

void BoardWorker::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    pty_.drop();
}

void BoardWorker::usb_drop() {
    engine_.set_usb_attached(false);
    pty_.drop();
}

bool BoardWorker::usb_attach() {
    if (!pty_.attach()) {
        return false;
    }
    engine_.set_usb_attached(true);
    return true;
}

void BoardWorker::run_loop() {
    uint8_t buf[256];
    while (running_.load()) {
        if (pty_.is_attached()) {
            const ssize_t n = pty_.poll_read(buf, sizeof(buf), 20);
            if (n > 0) {
                engine_.feed_bytes(buf, static_cast<size_t>(n));
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        engine_.tick(std::chrono::steady_clock::now());
    }
}

}  // namespace greenup::sim

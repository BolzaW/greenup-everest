// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "BoardWorker.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <unistd.h>

namespace greenup::test {

/// Thin test fixture binding a real `greenup::sim::BoardWorker` to a unique temporary PTY symlink.
class SimBoardFixture {
public:
    explicit SimBoardFixture(greenup::sim::BoardConfig cfg = {}) {
        static std::atomic<int> counter{0};
        const int id = ++counter;
        symlink_path_ = (std::filesystem::temp_directory_path() /
                         ("greenup_test_pty_" + std::to_string(getpid()) + "_" + std::to_string(id)))
                            .string();
        cfg.ramp_w_ms = 20;
        worker_ = std::make_unique<greenup::sim::BoardWorker>(std::move(cfg), symlink_path_);
    }

    ~SimBoardFixture() {
        stop();
    }

    SimBoardFixture(const SimBoardFixture&) = delete;
    SimBoardFixture& operator=(const SimBoardFixture&) = delete;

    bool start() {
        return worker_->start();
    }

    void stop() {
        if (worker_) {
            worker_->stop();
        }
        std::error_code ec;
        std::filesystem::remove(symlink_path_, ec);
    }

    const std::string& port_path() const {
        return symlink_path_;
    }

    greenup::sim::Fm6BoardEngine& engine() {
        return worker_->engine();
    }

    greenup::sim::BoardSnapshot snapshot() const {
        return worker_->engine().snapshot();
    }

private:
    std::string symlink_path_;
    std::unique_ptr<greenup::sim::BoardWorker> worker_;
};

} // namespace greenup::test

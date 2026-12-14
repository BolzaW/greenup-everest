// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "BoardWorker.hpp"
#include "RfidUsbEmulator.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace greenup::sim {

/// Unix domain socket JSON-line server for controlling simulated ATmega2560 boards & RFID reader from tests.
class SimControlServer {
public:
    SimControlServer(std::string socket_path,
                     std::vector<std::shared_ptr<BoardWorker>> boards,
                     std::shared_ptr<RfidUsbEmulator> rfid = nullptr);
    ~SimControlServer();

    SimControlServer(const SimControlServer&) = delete;
    SimControlServer& operator=(const SimControlServer&) = delete;

    bool start();
    void stop();

    /// Executes a single JSON-line request synchronously (also exposed for unit testing).
    std::string handle_request(const std::string& json_line);

private:
    void accept_loop();
    std::shared_ptr<BoardWorker> resolve_board(const std::string& side_arg) const;

    std::string socket_path_;
    std::vector<std::shared_ptr<BoardWorker>> boards_;
    std::shared_ptr<RfidUsbEmulator> rfid_;

    int listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace greenup::sim

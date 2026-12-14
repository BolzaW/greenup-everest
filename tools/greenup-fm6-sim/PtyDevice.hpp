// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace greenup::sim {

/// POSIX PTY pair wrapper with optional deterministic symlink path and USB hot-unplug simulation.
class PtyDevice {
public:
    explicit PtyDevice(std::string symlink_path = "");
    ~PtyDevice();

    PtyDevice(const PtyDevice&) = delete;
    PtyDevice& operator=(const PtyDevice&) = delete;

    /// Opens the PTY pair and creates the symlink (if configured).
    bool attach();

    /// Removes the symlink and closes the PTY fds (simulates physical USB unplug).
    void drop();

    bool is_attached() const;
    std::string device_path() const;
    std::string slave_path() const;

    bool write_raw(const uint8_t* data, size_t len);
    bool write_line(const std::string& line);
    ssize_t poll_read(uint8_t* buf, size_t max_len, int timeout_ms);

private:
    void close_fds_locked();
    void remove_symlink_locked();

    std::string symlink_path_;
    mutable std::mutex mutex_;
    int master_fd_{-1};
    int slave_fd_{-1};
    std::string slave_path_;
    bool attached_{false};
};

}  // namespace greenup::sim

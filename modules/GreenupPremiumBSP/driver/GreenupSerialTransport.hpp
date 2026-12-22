// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace greenup {

/// Result of a bounded `read_line()` call on the serial transport.
enum class ReadStatus : uint8_t {
    Line = 0,      ///< A complete ASCII line was extracted (without CR/LF)
    BootloaderEsc, ///< ATmega2560 bootloader ESC byte (`0x1B`) detected
    Timeout,       ///< No complete line arrived within `timeout_ms`
    Disconnected,  ///< EOF / POLLHUP / USB device unplugged
    Error,         ///< Unrecoverable I/O error
};

/// Low-level POSIX `termios` serial transport for Legrand ATmega2560 (`115200 8N1`).
/// Not thread-safe by itself; owned exclusively by `GreenupController`'s I/O thread.
class GreenupSerialTransport {
public:
    GreenupSerialTransport() = default;
    ~GreenupSerialTransport();

    GreenupSerialTransport(const GreenupSerialTransport&) = delete;
    GreenupSerialTransport& operator=(const GreenupSerialTransport&) = delete;

    /// Opens and configures the serial port (or Linux PTY) in raw 8N1 mode.
    bool open(const std::string& device_path, int baud_rate = 115200);

    /// Closes the file descriptor and clears internal buffers.
    void close();

    /// Returns true if the file descriptor is currently open.
    bool is_open() const {
        return fd_ >= 0;
    }

    /// Returns the currently opened device path.
    const std::string& device_path() const {
        return device_path_;
    }

    /// Flushes OS input queue and internal line buffer.
    void flush_input();

    /// Writes raw bytes to the serial port with bounded retry on `EAGAIN`/`EINTR`.
    bool write_raw(const uint8_t* data, size_t size);

    /// Sends one ASCII command terminated by `\r`.
    bool write_line(std::string_view command);

    /// Sends the 7-byte ATmega2560 bootloader exit sequence (`0x1B 0x01 ... 0x04`).
    bool send_bootloader_exit();

    /// Waits up to `timeout_ms` for a complete line (`\r\n`, `\n`, or `\r`) or `0x1B`.
    ReadStatus read_line(std::string& out_line, int timeout_ms);

    /// Returns candidate serial device paths (`/dev/ttyUSB*` sorted when `configured_port == "auto"`,
    /// or `<dir>/ttyUSB*` sorted when `configured_port == "auto:<dir>"`).
    static std::vector<std::string> discover_serial_candidates(const std::string& configured_port);

private:
    /// Attempts to extract a complete line or detect `0x1B` from `rx_buffer_`.
    /// Returns `Line`, `BootloaderEsc`, or `Timeout` (meaning more bytes needed).
    ReadStatus extract_from_buffer(std::string& out_line);

    int fd_{-1};
    std::string device_path_;
    std::string rx_buffer_;
};

} // namespace greenup

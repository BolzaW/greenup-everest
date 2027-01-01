// SPDX-License-Identifier: Apache-2.0

#include "GreenupSerialTransport.hpp"
#include "GreenupProtocol.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <termios.h>
#include <unistd.h>

namespace greenup {

namespace {

constexpr size_t kMaxRxBufferBytes = 4096;

speed_t baud_to_speed_t(int baud_rate) {
    switch (baud_rate) {
    case 9600:
        return B9600;
    case 19200:
        return B19200;
    case 38400:
        return B38400;
    case 57600:
        return B57600;
    case 115200:
        return B115200;
    case 230400:
        return B230400;
    default:
        return B115200;
    }
}

} // namespace

GreenupSerialTransport::~GreenupSerialTransport() {
    close();
}

bool GreenupSerialTransport::open(const std::string& device_path, int baud_rate) {
    close();

    const int fd = ::open(device_path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }

    // Acquire an exclusive advisory lock so concurrent dual-point driver instances
    // never interleave writes or split reads on the same serial port during discovery.
    // flock() is automatically released by the kernel even on SIGTERM/SIGKILL.
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }

    struct termios tty {};
    if (::tcgetattr(fd, &tty) != 0) {
        ::close(fd);
        return false;
    }

    ::cfmakeraw(&tty);

    const speed_t speed = baud_to_speed_t(baud_rate);
    ::cfsetispeed(&tty, speed);
    ::cfsetospeed(&tty, speed);

    tty.c_cflag &= ~static_cast<tcflag_t>(PARENB | CSTOPB | CSIZE | CRTSCTS);
    tty.c_cflag |= static_cast<tcflag_t>(CS8 | CREAD | CLOCAL);

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (::tcsetattr(fd, TCSANOW, &tty) != 0) {
        ::close(fd);
        return false;
    }

    ::tcflush(fd, TCIOFLUSH);

    fd_ = fd;
    device_path_ = device_path;
    rx_buffer_.clear();
    return true;
}

void GreenupSerialTransport::close() {
    if (fd_ >= 0) {
        (void)::flock(fd_, LOCK_UN);
        ::close(fd_);
        fd_ = -1;
    }
    device_path_.clear();
    rx_buffer_.clear();
}

void GreenupSerialTransport::flush_input() {
    if (fd_ >= 0) {
        ::tcflush(fd_, TCIFLUSH);
    }
    rx_buffer_.clear();
}

bool GreenupSerialTransport::write_raw(const uint8_t* data, size_t size) {
    if (fd_ < 0 || data == nullptr || size == 0) {
        return false;
    }

    size_t written = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);

    while (written < size) {
        const ssize_t n = ::write(fd_, data + written, size - written);
        if (n > 0) {
            written += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            const int remaining_ms =
                static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            struct pollfd pfd {};
            pfd.fd = fd_;
            pfd.events = POLLOUT;
            const int pr = ::poll(&pfd, 1, std::max(1, remaining_ms));
            if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                return false;
            }
            continue;
        }
        return false;
    }

    return true;
}

bool GreenupSerialTransport::write_line(std::string_view command) {
    std::string payload;
    payload.reserve(command.size() + 1);
    payload.append(command);
    payload.push_back('\r');
    return write_raw(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

bool GreenupSerialTransport::send_bootloader_exit() {
    return write_raw(kBootloaderExitSequence.data(), kBootloaderExitSequence.size());
}

ReadStatus GreenupSerialTransport::extract_from_buffer(std::string& out_line) {
    // Drop leading empty CR/LF separators
    while (!rx_buffer_.empty() && (rx_buffer_.front() == '\r' || rx_buffer_.front() == '\n')) {
        rx_buffer_.erase(rx_buffer_.begin());
    }

    if (rx_buffer_.empty()) {
        return ReadStatus::Timeout;
    }

    // Detect ATmega2560 bootloader ESC byte (0x1B) immediately
    const size_t esc_pos = rx_buffer_.find(static_cast<char>(kBootloaderEscByte));
    const size_t eol_pos = rx_buffer_.find_first_of("\r\n");

    if (esc_pos != std::string::npos && (eol_pos == std::string::npos || esc_pos < eol_pos)) {
        // Consume up to and including the ESC byte
        rx_buffer_.erase(0, esc_pos + 1);
        out_line.clear();
        return ReadStatus::BootloaderEsc;
    }

    if (eol_pos != std::string::npos) {
        out_line.assign(rx_buffer_.data(), eol_pos);
        size_t consume = eol_pos + 1;
        while (consume < rx_buffer_.size() && (rx_buffer_[consume] == '\r' || rx_buffer_[consume] == '\n')) {
            ++consume;
        }
        rx_buffer_.erase(0, consume);
        return ReadStatus::Line;
    }

    if (rx_buffer_.size() > kMaxRxBufferBytes) {
        rx_buffer_.clear();
    }

    return ReadStatus::Timeout;
}

ReadStatus GreenupSerialTransport::read_line(std::string& out_line, int timeout_ms) {
    if (fd_ < 0) {
        return ReadStatus::Disconnected;
    }

    const ReadStatus buffered = extract_from_buffer(out_line);
    if (buffered != ReadStatus::Timeout) {
        return buffered;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));

    while (true) {
        const auto now = std::chrono::steady_clock::now();
        const int remaining_ms =
            static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining_ms <= 0 && timeout_ms > 0) {
            return ReadStatus::Timeout;
        }

        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;

        const int pr = ::poll(&pfd, 1, std::max(0, remaining_ms));
        if (pr == 0) {
            return ReadStatus::Timeout;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return ReadStatus::Error;
        }

        if (pfd.revents & POLLNVAL) {
            return ReadStatus::Error;
        }

        if (pfd.revents & POLLIN) {
            char chunk[256];
            const ssize_t n = ::read(fd_, chunk, sizeof(chunk));
            if (n > 0) {
                rx_buffer_.append(chunk, static_cast<size_t>(n));
                const ReadStatus st = extract_from_buffer(out_line);
                if (st != ReadStatus::Timeout) {
                    return st;
                }
                if (timeout_ms == 0) {
                    return ReadStatus::Timeout;
                }
                continue;
            }
            if (n == 0) {
                return ReadStatus::Disconnected;
            }
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                if (timeout_ms == 0) {
                    return ReadStatus::Timeout;
                }
                continue;
            }
            if (errno == EIO || errno == ENXIO || errno == ENODEV) {
                return ReadStatus::Disconnected;
            }
            return ReadStatus::Error;
        }

        if (pfd.revents & (POLLHUP | POLLERR)) {
            return ReadStatus::Disconnected;
        }
    }
}

std::vector<std::string> GreenupSerialTransport::discover_serial_candidates(const std::string& configured_port) {
    std::string search_dir;
    if (configured_port.empty() || configured_port == "auto") {
        search_dir = "/dev";
    } else if (configured_port.rfind("auto:", 0) == 0) {
        search_dir = configured_port.substr(5);
        while (search_dir.size() > 1 && search_dir.back() == '/') {
            search_dir.pop_back();
        }
        if (search_dir.empty()) {
            search_dir = "/dev";
        }
    } else {
        return {configured_port};
    }

    std::vector<std::string> candidates;
    DIR* dir = ::opendir(search_dir.c_str());
    if (dir == nullptr) {
        return candidates;
    }

    const std::string prefix = (search_dir == "/") ? "/" : (search_dir + "/");
    while (struct dirent* entry = ::readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name.rfind("ttyUSB", 0) == 0) {
            candidates.emplace_back(prefix + std::string(name));
        }
    }
    ::closedir(dir);

    std::sort(candidates.begin(), candidates.end());
    return candidates;
}

} // namespace greenup

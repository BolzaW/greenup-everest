// SPDX-License-Identifier: Apache-2.0

#include "UsbAcmRfidReader.hpp"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace greenup::rfid {

namespace {

speed_t baud_to_speed_t(int baud_rate) {
    switch (baud_rate) {
    case 1200:
        return B1200;
    case 2400:
        return B2400;
    case 4800:
        return B4800;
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
    default:
        return B9600;
    }
}

} // namespace

UsbAcmRfidReader::UsbAcmRfidReader(UsbAcmConfig config, UidCallback on_uid, StatusCallback on_status) :
    config_(std::move(config)),
    on_uid_(std::move(on_uid)),
    on_status_(std::move(on_status)),
    debouncer_(config_.debounce_ms) {
}

UsbAcmRfidReader::~UsbAcmRfidReader() {
    stop();
}

bool UsbAcmRfidReader::probe_device(const std::string& serial_port) {
    if (serial_port.empty()) {
        return false;
    }
    const int fd = ::open(serial_port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    ::close(fd);
    return true;
}

void UsbAcmRfidReader::start() {
    if (running_.exchange(true)) {
        return;
    }
    stop_requested_.store(false);
    thread_ = std::thread(&UsbAcmRfidReader::run_loop, this);
}

void UsbAcmRfidReader::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    stop_requested_.store(true);
    if (thread_.joinable()) {
        thread_.join();
    }
    connected_.store(false);
}

int UsbAcmRfidReader::open_port() const {
    const int fd = ::open(config_.serial_port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }

    struct termios tty {};
    if (::tcgetattr(fd, &tty) != 0) {
        ::close(fd);
        return -1;
    }

    ::cfmakeraw(&tty);
    const speed_t speed = baud_to_speed_t(config_.baud_rate);
    ::cfsetispeed(&tty, speed);
    ::cfsetospeed(&tty, speed);

    tty.c_cflag &= ~static_cast<tcflag_t>(PARENB | CSTOPB | CSIZE | CRTSCTS);
    tty.c_cflag |= static_cast<tcflag_t>(CS8 | CREAD | CLOCAL);
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (::tcsetattr(fd, TCSANOW, &tty) != 0) {
        ::close(fd);
        return -1;
    }

    ::tcflush(fd, TCIFLUSH);
    return fd;
}

void UsbAcmRfidReader::run_loop() {
    bool warned_missing = false;

    while (!stop_requested_.load()) {
        const int fd = open_port();
        if (fd < 0) {
            if (!warned_missing && on_status_) {
                on_status_(false, "USB RFID reader not available on " + config_.serial_port + " (waiting)");
                warned_missing = true;
            }
            const int slices = std::max(1, config_.reconnect_delay_ms / 50);
            for (int i = 0; i < slices && !stop_requested_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            continue;
        }

        warned_missing = false;
        connected_.store(true);
        if (on_status_) {
            on_status_(false, "Connected to USB RFID reader on " + config_.serial_port);
        }

        std::string rx_buf;
        while (!stop_requested_.load()) {
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = POLLIN;
            const int pr = ::poll(&pfd, 1, 100);
            if (pr == 0) {
                continue;
            }
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                break;
            }
            if (pfd.revents & POLLIN) {
                char chunk[128];
                const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                if (n <= 0) {
                    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                        continue;
                    }
                    break;
                }
                rx_buf.append(chunk, static_cast<size_t>(n));
                size_t eol = std::string::npos;
                while ((eol = rx_buf.find_first_of("\r\n")) != std::string::npos) {
                    const std::string line = rx_buf.substr(0, eol);
                    rx_buf.erase(0, eol + 1);
                    if (auto uid = normalize_usb_uid(line)) {
                        if (debouncer_.should_emit(*uid) && on_uid_) {
                            on_uid_(*uid);
                        }
                    }
                }
                if (rx_buf.size() > 256) {
                    rx_buf.clear();
                }
            }
        }

        ::close(fd);
        connected_.store(false);
        if (!stop_requested_.load() && on_status_) {
            on_status_(true, "USB RFID reader disconnected from " + config_.serial_port);
        }
    }
}

} // namespace greenup::rfid

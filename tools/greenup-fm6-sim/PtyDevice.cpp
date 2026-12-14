// SPDX-License-Identifier: Apache-2.0

#include "PtyDevice.hpp"

#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <termios.h>
#include <unistd.h>

namespace greenup::sim {

PtyDevice::PtyDevice(std::string symlink_path) : symlink_path_(std::move(symlink_path)) {}

PtyDevice::~PtyDevice() {
    drop();
}

bool PtyDevice::attach() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (attached_) {
        return true;
    }

    int mfd = -1;
    int sfd = -1;
    char slave_name[256] = {};
    if (::openpty(&mfd, &sfd, slave_name, nullptr, nullptr) != 0) {
        return false;
    }

    struct termios tty {};
    if (::tcgetattr(mfd, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(mfd, TCSANOW, &tty);
    }
    if (::tcgetattr(sfd, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(sfd, TCSANOW, &tty);
    }

    const int flags = ::fcntl(mfd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(mfd, F_SETFL, flags | O_NONBLOCK);
    }

    master_fd_ = mfd;
    slave_fd_ = sfd;
    slave_path_ = slave_name;

    if (!symlink_path_.empty()) {
        std::error_code ec;
        const std::filesystem::path link_p(symlink_path_);
        if (link_p.has_parent_path()) {
            std::filesystem::create_directories(link_p.parent_path(), ec);
        }
        std::filesystem::remove(link_p, ec);
        std::filesystem::create_symlink(slave_path_, link_p, ec);
        if (ec) {
            close_fds_locked();
            return false;
        }
    }

    attached_ = true;
    return true;
}

void PtyDevice::drop() {
    std::lock_guard<std::mutex> lock(mutex_);
    remove_symlink_locked();
    close_fds_locked();
    attached_ = false;
}

void PtyDevice::close_fds_locked() {
    if (master_fd_ >= 0) {
        ::close(master_fd_);
        master_fd_ = -1;
    }
    if (slave_fd_ >= 0) {
        ::close(slave_fd_);
        slave_fd_ = -1;
    }
    slave_path_.clear();
}

void PtyDevice::remove_symlink_locked() {
    if (!symlink_path_.empty()) {
        std::error_code ec;
        std::filesystem::remove(symlink_path_, ec);
    }
}

bool PtyDevice::is_attached() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return attached_;
}

std::string PtyDevice::device_path() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!symlink_path_.empty()) {
        return symlink_path_;
    }
    return slave_path_;
}

std::string PtyDevice::slave_path() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return slave_path_;
}

bool PtyDevice::write_raw(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (master_fd_ < 0) {
        return false;
    }
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::write(master_fd_, data + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool PtyDevice::write_line(const std::string& line) {
    const std::string framed = line + "\r\n";
    return write_raw(reinterpret_cast<const uint8_t*>(framed.data()), framed.size());
}

ssize_t PtyDevice::poll_read(uint8_t* buf, size_t max_len, int timeout_ms) {
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fd = master_fd_;
    }
    if (fd < 0) {
        return -1;
    }

    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, timeout_ms);
    if (pr <= 0) {
        return 0;
    }
    if (!(pfd.revents & POLLIN)) {
        return 0;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (master_fd_ < 0) {
        return -1;
    }
    const ssize_t n = ::read(master_fd_, buf, max_len);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    return n;
}

}  // namespace greenup::sim

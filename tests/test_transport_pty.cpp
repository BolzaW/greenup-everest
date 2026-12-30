// SPDX-License-Identifier: Apache-2.0

#include "GreenupProtocol.hpp"
#include "GreenupSerialTransport.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <pty.h>
#include <termios.h>
#include <unistd.h>

namespace greenup {
namespace {

class RawPtyPair {
public:
    RawPtyPair() {
        char name[256] = {};
        if (::openpty(&master_fd_, &slave_fd_, name, nullptr, nullptr) == 0) {
            struct termios tty {};
            if (::tcgetattr(master_fd_, &tty) == 0) {
                ::cfmakeraw(&tty);
                ::tcsetattr(master_fd_, TCSANOW, &tty);
            }
            if (::tcgetattr(slave_fd_, &tty) == 0) {
                ::cfmakeraw(&tty);
                ::tcsetattr(slave_fd_, TCSANOW, &tty);
            }
            slave_path_ = name;
        }
    }

    ~RawPtyPair() {
        close_master();
        if (slave_fd_ >= 0) {
            ::close(slave_fd_);
        }
    }

    void close_master() {
        if (master_fd_ >= 0) {
            ::close(master_fd_);
            master_fd_ = -1;
        }
    }

    int master_fd() const {
        return master_fd_;
    }
    const std::string& slave_path() const {
        return slave_path_;
    }

private:
    int master_fd_{-1};
    int slave_fd_{-1};
    std::string slave_path_;
};

TEST(GreenupSerialTransportTest, WritesCrTerminatedAndReadsMultiLineFraming) {
    RawPtyPair pty;
    ASSERT_FALSE(pty.slave_path().empty());

    GreenupSerialTransport transport;
    ASSERT_TRUE(transport.open(pty.slave_path(), 115200));
    EXPECT_TRUE(transport.is_open());

    // TX appends '\r'
    ASSERT_TRUE(transport.write_line("State?"));
    char rx_buf[32] = {};
    const ssize_t n = ::read(pty.master_fd(), rx_buf, sizeof(rx_buf));
    ASSERT_EQ(n, 7);
    EXPECT_EQ(std::string(rx_buf, static_cast<size_t>(n)), "State?\r");

    // RX splits multiple CRLF lines from a single burst
    const char* burst = "State:A\r\nE:0000\r\n";
    ASSERT_EQ(::write(pty.master_fd(), burst, std::strlen(burst)), static_cast<ssize_t>(std::strlen(burst)));

    std::string line1;
    std::string line2;
    EXPECT_EQ(transport.read_line(line1, 200), ReadStatus::Line);
    EXPECT_EQ(line1, "State:A");
    EXPECT_EQ(transport.read_line(line2, 200), ReadStatus::Line);
    EXPECT_EQ(line2, "E:0000");

    // Timeout when idle
    std::string empty;
    EXPECT_EQ(transport.read_line(empty, 30), ReadStatus::Timeout);
}

TEST(GreenupSerialTransportTest, DetectsBootloaderEscAndSendsSevenByteExitSequence) {
    RawPtyPair pty;
    ASSERT_FALSE(pty.slave_path().empty());

    GreenupSerialTransport transport;
    ASSERT_TRUE(transport.open(pty.slave_path(), 115200));

    const uint8_t esc = kBootloaderEscByte;
    ASSERT_EQ(::write(pty.master_fd(), &esc, 1), 1);

    std::string line;
    EXPECT_EQ(transport.read_line(line, 200), ReadStatus::BootloaderEsc);

    ASSERT_TRUE(transport.send_bootloader_exit());
    uint8_t received[16] = {};
    const ssize_t n = ::read(pty.master_fd(), received, sizeof(received));
    ASSERT_EQ(n, static_cast<ssize_t>(kBootloaderExitSequence.size()));
    EXPECT_EQ(std::memcmp(received, kBootloaderExitSequence.data(), kBootloaderExitSequence.size()), 0);
}

TEST(GreenupSerialTransportTest, DetectsDisconnectWhenPeerCloses) {
    RawPtyPair pty;
    ASSERT_FALSE(pty.slave_path().empty());

    GreenupSerialTransport transport;
    ASSERT_TRUE(transport.open(pty.slave_path(), 115200));

    pty.close_master();

    std::string line;
    const ReadStatus st = transport.read_line(line, 200);
    EXPECT_EQ(st, ReadStatus::Disconnected);
}

TEST(GreenupSerialTransportTest, DiscoversAutoCandidatesInCustomDirectory) {
    const auto tmp_dir = std::filesystem::temp_directory_path() / "greenup_discover_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(tmp_dir, ec));

    // Create dummy entries: only ttyUSB* should be returned, sorted lexicographically
    { std::ofstream(tmp_dir / "ttyUSB1"); }
    { std::ofstream(tmp_dir / "ttyUSB0"); }
    { std::ofstream(tmp_dir / "ttyACM0"); }
    { std::ofstream(tmp_dir / "other_dev"); }

    const auto found = GreenupSerialTransport::discover_serial_candidates("auto:" + tmp_dir.string() + "/");
    ASSERT_EQ(found.size(), 2U);
    EXPECT_EQ(found[0], (tmp_dir / "ttyUSB0").string());
    EXPECT_EQ(found[1], (tmp_dir / "ttyUSB1").string());

    // Explicit path passthrough
    const auto explicit_list = GreenupSerialTransport::discover_serial_candidates("/tmp/custom_port");
    ASSERT_EQ(explicit_list.size(), 1U);
    EXPECT_EQ(explicit_list[0], "/tmp/custom_port");

    // Non-existent directory returns empty vector cleanly
    const auto missing = GreenupSerialTransport::discover_serial_candidates("auto:/tmp/greenup_nonexistent_dir_12345");
    EXPECT_TRUE(missing.empty());

    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(GreenupSerialTransportTest, ExclusiveLockPreventsConcurrentOpens) {
    RawPtyPair pty;
    ASSERT_FALSE(pty.slave_path().empty());

    GreenupSerialTransport first;
    GreenupSerialTransport second;
    ASSERT_TRUE(first.open(pty.slave_path(), 115200));
    EXPECT_FALSE(second.open(pty.slave_path(), 115200));

    first.close();
    EXPECT_TRUE(second.open(pty.slave_path(), 115200));

    second.close();
}

} // namespace
} // namespace greenup

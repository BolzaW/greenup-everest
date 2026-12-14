// SPDX-License-Identifier: Apache-2.0

#include "RfidUidCodec.hpp"
#include "UsbAcmRfidReader.hpp"

#include <chrono>
#include <cstring>
#include <gtest/gtest.h>
#include <mutex>
#include <pty.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace greenup::rfid::test {
namespace {

TEST(GreenupRfidCodecTest, NormalizesUsbAcmHexUids) {
    EXPECT_EQ(normalize_usb_uid("04a1b2c3\r\n"), "04A1B2C3");
    EXPECT_EQ(normalize_usb_uid("  de ad:be ef \n"), "DEADBEEF");
    EXPECT_FALSE(normalize_usb_uid("").has_value());
    EXPECT_FALSE(normalize_usb_uid("AB").has_value());
    EXPECT_FALSE(normalize_usb_uid("   \r\n").has_value());
}

TEST(GreenupRfidCodecTest, DecodesWiegand34WithLegrandLittleEndianByteReversal) {
    // 32-bit payload 0x04A1B2C3 wrapped with leading parity 1 and trailing parity 0 -> 34 bits
    const uint64_t payload = 0x04A1B2C3ULL;
    const uint64_t frame_34 = (1ULL << 33U) | (payload << 1U) | 0ULL;

    // Big-endian (reverse_bytes = false)
    EXPECT_EQ(decode_wiegand34(frame_34, 34, /*reverse_bytes=*/false), "04A1B2C3");
    // Legacy Legrand KitCom little-endian byte order (reverse_bytes = true)
    EXPECT_EQ(decode_wiegand34(frame_34, 34, /*reverse_bytes=*/true), "C3B2A104");

    // Zero-padded small UID (0x00112233 -> reversed 33221100)
    const uint64_t small_frame = (0x00112233ULL << 1U);
    EXPECT_EQ(decode_wiegand34(small_frame, 34, false), "00112233");
    EXPECT_EQ(decode_wiegand34(small_frame, 34, true), "33221100");

    // Wrong bit counts rejected (e.g. 26-bit or noise)
    EXPECT_FALSE(decode_wiegand34(frame_34, 26, true).has_value());
    EXPECT_FALSE(decode_wiegand34(frame_34, 33, true).has_value());
    EXPECT_FALSE(decode_wiegand34(frame_34, 35, true).has_value());
}

TEST(GreenupRfidCodecTest, DebouncesRepeatedSameUidButAllowsDifferentUidImmediately) {
    RfidDebouncer debouncer(2000);
    const auto t0 = std::chrono::steady_clock::now();

    EXPECT_TRUE(debouncer.should_emit("04A1B2C3", t0));
    EXPECT_FALSE(debouncer.should_emit("04A1B2C3", t0 + std::chrono::milliseconds(500)));
    EXPECT_TRUE(debouncer.should_emit("DEADBEEF", t0 + std::chrono::milliseconds(600)));
    EXPECT_TRUE(debouncer.should_emit("04A1B2C3", t0 + std::chrono::milliseconds(700)));
    EXPECT_TRUE(debouncer.should_emit("04A1B2C3", t0 + std::chrono::milliseconds(2701)));
}

TEST(GreenupRfidReaderTest, ReadsAndDebouncesBadgesOverPosixPty) {
    int master_fd = -1;
    int slave_fd = -1;
    char slave_name[256] = {};
    ASSERT_EQ(::openpty(&master_fd, &slave_fd, slave_name, nullptr, nullptr), 0);

    struct termios tty {};
    if (::tcgetattr(master_fd, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(master_fd, TCSANOW, &tty);
    }
    if (::tcgetattr(slave_fd, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(slave_fd, TCSANOW, &tty);
    }

    std::mutex mtx;
    std::vector<std::string> uids;

    UsbAcmConfig cfg{};
    cfg.serial_port = slave_name;
    cfg.baud_rate = 9600;
    cfg.debounce_ms = 1000;
    cfg.reconnect_delay_ms = 50;

    UsbAcmRfidReader reader(
        cfg,
        [&](const std::string& uid) {
            std::lock_guard<std::mutex> lock(mtx);
            uids.push_back(uid);
        });
    reader.start();

    // Wait for connection
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!reader.is_connected() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(reader.is_connected());

    // Emit duplicate badge + different badge
    const char* burst = "04a1b2c3\r\n04a1b2c3\r\n11223344\r\n";
    ASSERT_EQ(::write(master_fd, burst, std::strlen(burst)), static_cast<ssize_t>(std::strlen(burst)));

    const auto wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < wait_end) {
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (uids.size() >= 2U) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    reader.stop();
    ::close(master_fd);
    ::close(slave_fd);

    ASSERT_EQ(uids.size(), 2U);
    EXPECT_EQ(uids[0], "04A1B2C3");
    EXPECT_EQ(uids[1], "11223344");
}

TEST(GreenupRfidReaderTest, HandlesMissingPortWithoutFloodingAndSupportsAlternateBaudRate) {
    // 1. Missing port reports error status once and never crashes across reconnect attempts
    std::mutex status_mtx;
    std::vector<std::pair<bool, std::string>> statuses;
    UsbAcmConfig missing_cfg{};
    missing_cfg.serial_port = "/tmp/greenup_nonexistent_ttyACM99";
    missing_cfg.reconnect_delay_ms = 30;
    UsbAcmRfidReader missing_reader(
        missing_cfg,
        [](const std::string&) {},
        [&](bool is_err, const std::string& msg) {
            std::lock_guard<std::mutex> lk(status_mtx);
            statuses.emplace_back(is_err, msg);
        });
    missing_reader.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_FALSE(missing_reader.is_connected());
    missing_reader.stop();
    {
        std::lock_guard<std::mutex> lk(status_mtx);
        ASSERT_EQ(statuses.size(), 1U);
        EXPECT_FALSE(statuses[0].first);  // Missing ttyACM0 is logged quietly (non-error) once
    }

    // 2. Alternate baud rate (1200) and mixed non-hex framing characters
    int master_fd = -1;
    int slave_fd = -1;
    char slave_name[256]{};
    ASSERT_EQ(::openpty(&master_fd, &slave_fd, slave_name, nullptr, nullptr), 0);

    struct termios tio {};
    ASSERT_EQ(::tcgetattr(slave_fd, &tio), 0);
    ::cfmakeraw(&tio);
    ::tcsetattr(slave_fd, TCSANOW, &tio);

    std::mutex mtx;
    std::vector<std::string> uids;
    UsbAcmConfig alt_cfg{};
    alt_cfg.serial_port = slave_name;
    alt_cfg.baud_rate = 1200;
    alt_cfg.debounce_ms = 500;
    alt_cfg.reconnect_delay_ms = 40;

    UsbAcmRfidReader reader(
        alt_cfg,
        [&](const std::string& uid) {
            std::lock_guard<std::mutex> lk(mtx);
            uids.push_back(uid);
        });
    reader.start();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!reader.is_connected() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(reader.is_connected());

    const char* msg = "\x02" "ab:cd-ef!\n";
    ASSERT_EQ(::write(master_fd, msg, std::strlen(msg)), static_cast<ssize_t>(std::strlen(msg)));

    const auto wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < wait_end) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            if (!uids.empty()) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    reader.stop();
    ::close(master_fd);
    ::close(slave_fd);

    ASSERT_EQ(uids.size(), 1U);
    EXPECT_EQ(uids[0], "ABCDEF");
}

}  // namespace
}  // namespace greenup::rfid::test

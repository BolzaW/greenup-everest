// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace greenup::rfid {

/// Backend selection matching `GreenupRfidReader/manifest.yaml`.
enum class ReaderBackend : uint8_t {
    Auto = 0,
    UsbAcm,
    WiegandGpio,
    Disabled,
};

/// Parses `reader_type` config string (`"auto"`, `"usb_acm"`, `"wiegand_gpio"`, `"disabled"`).
ReaderBackend parse_reader_backend(std::string_view value);

/// Normalizes an ASCII line from the Legrand V02 USB CDC RFID reader (`/dev/ttyACM0`).
/// Strips whitespace/control characters, uppercases hex digits, and validates `[4..32]` hex chars.
std::optional<std::string> normalize_usb_uid(std::string_view raw_line);

/// Decodes a 34-bit Wiegand frame (`WieagandTest/wiegand.c` + `UsageManagment.java`).
/// - Requires `bit_count == 34`.
/// - Strips leading & trailing parity bits (`(raw_bits >> 1) & 0xFFFFFFFF`).
/// - Formats as 8 uppercase hex chars (`0`-padded) and reverses the 4 bytes when `reverse_bytes == true`
///   (`B3B2B1B0 -> B0B1B2B3`) for compatibility with legacy Legrand KitCom `RFIDList` / OCPP `idTag`s.
std::optional<std::string> decode_wiegand34(uint64_t raw_bits, int bit_count, bool reverse_bytes = true);

/// Time-based debouncer preventing duplicate token emissions while holding a badge near the antenna.
class RfidDebouncer {
public:
    explicit RfidDebouncer(int debounce_ms = 2000);

    /// Returns true if `uid` should be emitted now, updating internal state.
    bool should_emit(const std::string& uid,
                     std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /// Resets debounce memory.
    void reset();

private:
    int debounce_ms_;
    std::string last_uid_;
    std::optional<std::chrono::steady_clock::time_point> last_emit_;
};

}  // namespace greenup::rfid

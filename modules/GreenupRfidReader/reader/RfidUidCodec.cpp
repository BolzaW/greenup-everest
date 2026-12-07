// SPDX-License-Identifier: Apache-2.0

#include "RfidUidCodec.hpp"

#include <cctype>
#include <cstdio>

namespace greenup::rfid {

ReaderBackend parse_reader_backend(std::string_view value) {
    if (value == "usb_acm") {
        return ReaderBackend::UsbAcm;
    }
    if (value == "wiegand_gpio") {
        return ReaderBackend::WiegandGpio;
    }
    if (value == "disabled") {
        return ReaderBackend::Disabled;
    }
    return ReaderBackend::Auto;
}

std::optional<std::string> normalize_usb_uid(std::string_view raw_line) {
    std::string cleaned;
    cleaned.reserve(raw_line.size());
    for (unsigned char ch : raw_line) {
        if (std::isxdigit(ch)) {
            cleaned.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    if (cleaned.size() < 4 || cleaned.size() > 32) {
        return std::nullopt;
    }
    return cleaned;
}

std::optional<std::string> decode_wiegand34(uint64_t raw_bits, int bit_count, bool reverse_bytes) {
    if (bit_count != 34) {
        return std::nullopt;
    }

    // Strip trailing parity bit (bit 0) and leading parity bit (bit 33), keeping 32 payload bits
    const uint32_t payload = static_cast<uint32_t>((raw_bits >> 1U) & 0xFFFFFFFFULL);

    uint32_t ordered = payload;
    if (reverse_bytes) {
        // B3 B2 B1 B0 -> B0 B1 B2 B3 (matches Legrand UsageManagment.java:80-85)
        ordered = ((payload & 0x000000FFU) << 24U) |
                  ((payload & 0x0000FF00U) << 8U) |
                  ((payload & 0x00FF0000U) >> 8U) |
                  ((payload & 0xFF000000U) >> 24U);
    }

    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08X", ordered);
    return std::string(buf);
}

RfidDebouncer::RfidDebouncer(int debounce_ms) : debounce_ms_(debounce_ms) {}

bool RfidDebouncer::should_emit(const std::string& uid,
                                std::chrono::steady_clock::time_point now) {
    if (uid.empty()) {
        return false;
    }
    if (last_emit_.has_value() && uid == last_uid_) {
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_emit_).count();
        if (elapsed_ms < debounce_ms_) {
            return false;
        }
    }
    last_uid_ = uid;
    last_emit_ = now;
    return true;
}

void RfidDebouncer::reset() {
    last_uid_.clear();
    last_emit_.reset();
}

}  // namespace greenup::rfid

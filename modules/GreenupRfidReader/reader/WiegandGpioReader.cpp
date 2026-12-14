// SPDX-License-Identifier: Apache-2.0

#include "WiegandGpioReader.hpp"

#include <chrono>

#if defined(GREENUP_HAVE_LIBGPIOD)
#include <gpiod.h>
#endif

namespace greenup::rfid {

namespace {

#if defined(GREENUP_HAVE_LIBGPIOD) && defined(GREENUP_LIBGPIOD_V2)
std::string normalize_gpio_chip_path(const std::string& gpio_chip) {
    if (gpio_chip.empty() || gpio_chip.front() == '/') {
        return gpio_chip;
    }
    return "/dev/" + gpio_chip;
}
#endif

}  // namespace

WiegandGpioReader::WiegandGpioReader(WiegandGpioConfig config, UidCallback on_uid, StatusCallback on_status)
    : config_(std::move(config)),
      on_uid_(std::move(on_uid)),
      on_status_(std::move(on_status)),
      debouncer_(config_.debounce_ms) {}

WiegandGpioReader::~WiegandGpioReader() {
    stop();
}

bool WiegandGpioReader::probe_chip(const std::string& gpio_chip) {
#if defined(GREENUP_HAVE_LIBGPIOD) && defined(GREENUP_LIBGPIOD_V2)
    if (gpio_chip.empty()) {
        return false;
    }
    const std::string path = normalize_gpio_chip_path(gpio_chip);
    gpiod_chip* chip = ::gpiod_chip_open(path.c_str());
    if (chip == nullptr) {
        return false;
    }
    ::gpiod_chip_close(chip);
    return true;
#elif defined(GREENUP_HAVE_LIBGPIOD)
    if (gpio_chip.empty()) {
        return false;
    }
    gpiod_chip* chip = ::gpiod_chip_open_by_name(gpio_chip.c_str());
    if (chip == nullptr) {
        return false;
    }
    ::gpiod_chip_close(chip);
    return true;
#else
    (void)gpio_chip;
    return false;
#endif
}

void WiegandGpioReader::start() {
    if (running_.exchange(true)) {
        return;
    }
    stop_requested_.store(false);
    thread_ = std::thread(&WiegandGpioReader::run_loop, this);
}

void WiegandGpioReader::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    stop_requested_.store(true);
    if (thread_.joinable()) {
        thread_.join();
    }
    active_.store(false);
}

void WiegandGpioReader::run_loop() {
#if !defined(GREENUP_HAVE_LIBGPIOD)
    if (on_status_) {
        on_status_(true, "Wiegand GPIO reader unavailable: built without libgpiod");
    }
    return;
#elif defined(GREENUP_LIBGPIOD_V2)
    const std::string chip_path = normalize_gpio_chip_path(config_.gpio_chip);
    gpiod_chip* chip = ::gpiod_chip_open(chip_path.c_str());
    if (chip == nullptr) {
        if (on_status_) {
            on_status_(true, "Could not open GPIO chip '" + chip_path + "' for Wiegand-34 reader");
        }
        return;
    }

    gpiod_line_settings* settings = ::gpiod_line_settings_new();
    gpiod_line_config* line_cfg = ::gpiod_line_config_new();
    gpiod_request_config* req_cfg = ::gpiod_request_config_new();
    gpiod_edge_event_buffer* event_buf = ::gpiod_edge_event_buffer_new(64);
    if (!settings || !line_cfg || !req_cfg || !event_buf) {
        if (event_buf) ::gpiod_edge_event_buffer_free(event_buf);
        if (req_cfg) ::gpiod_request_config_free(req_cfg);
        if (line_cfg) ::gpiod_line_config_free(line_cfg);
        if (settings) ::gpiod_line_settings_free(settings);
        ::gpiod_chip_close(chip);
        if (on_status_) {
            on_status_(true, "Failed to allocate libgpiod v2 structures for Wiegand-34 reader");
        }
        return;
    }

    ::gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
    ::gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_FALLING);

    const unsigned int offsets[2] = {
        static_cast<unsigned int>(config_.d0_gpio),
        static_cast<unsigned int>(config_.d1_gpio),
    };
    if (::gpiod_line_config_add_line_settings(line_cfg, offsets, 2, settings) != 0) {
        ::gpiod_edge_event_buffer_free(event_buf);
        ::gpiod_request_config_free(req_cfg);
        ::gpiod_line_config_free(line_cfg);
        ::gpiod_line_settings_free(settings);
        ::gpiod_chip_close(chip);
        if (on_status_) {
            on_status_(true, "Failed to configure Wiegand GPIO lines D0/D1 on '" + chip_path + "'");
        }
        return;
    }

    ::gpiod_request_config_set_consumer(req_cfg, "greenup-rfid");
    gpiod_line_request* request = ::gpiod_chip_request_lines(chip, req_cfg, line_cfg);
    ::gpiod_request_config_free(req_cfg);
    ::gpiod_line_config_free(line_cfg);
    ::gpiod_line_settings_free(settings);

    if (request == nullptr) {
        ::gpiod_edge_event_buffer_free(event_buf);
        ::gpiod_chip_close(chip);
        if (on_status_) {
            on_status_(true, "Failed to request falling-edge events on Wiegand GPIO lines");
        }
        return;
    }

    active_.store(true);
    if (on_status_) {
        on_status_(false,
                   "Wiegand-34 GPIO reader active on " + chip_path +
                   " (D0=GPIO" + std::to_string(config_.d0_gpio) +
                   ", D1=GPIO" + std::to_string(config_.d1_gpio) + ")");
    }

    uint64_t raw_bits = 0;
    int bit_count = 0;

    while (!stop_requested_.load()) {
        const int64_t timeout_ns = (bit_count > 0)
            ? static_cast<int64_t>(config_.frame_timeout_ms) * 1000000LL
            : 200000000LL;

        const int ret = ::gpiod_line_request_wait_edge_events(request, timeout_ns);
        if (ret < 0) {
            break;
        }
        if (ret == 0) {
            if (bit_count > 0) {
                if (auto uid = decode_wiegand34(raw_bits, bit_count, config_.reverse_uid_bytes)) {
                    if (debouncer_.should_emit(*uid) && on_uid_) {
                        on_uid_(*uid);
                    }
                }
                raw_bits = 0;
                bit_count = 0;
            }
            continue;
        }

        const int num_events = ::gpiod_line_request_read_edge_events(request, event_buf, 64);
        if (num_events < 0) {
            break;
        }
        for (int i = 0; i < num_events; ++i) {
            gpiod_edge_event* ev = ::gpiod_edge_event_buffer_get_event(event_buf, static_cast<unsigned long>(i));
            if (ev == nullptr || ::gpiod_edge_event_get_event_type(ev) != GPIOD_EDGE_EVENT_FALLING_EDGE) {
                continue;
            }
            const unsigned int offset = ::gpiod_edge_event_get_line_offset(ev);
            if (bit_count < 64) {
                raw_bits <<= 1U;
                if (offset == static_cast<unsigned int>(config_.d1_gpio)) {
                    raw_bits |= 1ULL;
                }
                ++bit_count;
            }
        }
    }

    ::gpiod_edge_event_buffer_free(event_buf);
    ::gpiod_line_request_release(request);
    ::gpiod_chip_close(chip);
    active_.store(false);
#else
    gpiod_chip* chip = ::gpiod_chip_open_by_name(config_.gpio_chip.c_str());
    if (chip == nullptr) {
        if (on_status_) {
            on_status_(true, "Could not open GPIO chip '" + config_.gpio_chip + "' for Wiegand-34 reader");
        }
        return;
    }

    gpiod_line* d0_line = ::gpiod_chip_get_line(chip, static_cast<unsigned int>(config_.d0_gpio));
    gpiod_line* d1_line = ::gpiod_chip_get_line(chip, static_cast<unsigned int>(config_.d1_gpio));
    if (d0_line == nullptr || d1_line == nullptr) {
        if (on_status_) {
            on_status_(true, "Could not get Wiegand GPIO lines D0/D1 on '" + config_.gpio_chip + "'");
        }
        ::gpiod_chip_close(chip);
        return;
    }

    gpiod_line_bulk bulk{};
    ::gpiod_line_bulk_init(&bulk);
    ::gpiod_line_bulk_add(&bulk, d0_line);
    ::gpiod_line_bulk_add(&bulk, d1_line);

    if (::gpiod_line_request_bulk_falling_edge_events(&bulk, "greenup-rfid") != 0) {
        if (on_status_) {
            on_status_(true, "Failed to request falling-edge events on Wiegand GPIO lines");
        }
        ::gpiod_chip_close(chip);
        return;
    }

    active_.store(true);
    if (on_status_) {
        on_status_(false,
                   "Wiegand-34 GPIO reader active on " + config_.gpio_chip +
                   " (D0=GPIO" + std::to_string(config_.d0_gpio) +
                   ", D1=GPIO" + std::to_string(config_.d1_gpio) + ")");
    }

    uint64_t raw_bits = 0;
    int bit_count = 0;

    while (!stop_requested_.load()) {
        struct timespec ts {};
        if (bit_count > 0) {
            ts.tv_sec = 0;
            ts.tv_nsec = static_cast<long>(config_.frame_timeout_ms) * 1000000L;
        } else {
            ts.tv_sec = 0;
            ts.tv_nsec = 200000000L;  // 200 ms idle poll slice
        }

        gpiod_line_bulk event_bulk{};
        ::gpiod_line_bulk_init(&event_bulk);

        const int ret = ::gpiod_line_event_wait_bulk(&bulk, &ts, &event_bulk);
        if (ret < 0) {
            break;
        }

        if (ret == 0) {
            if (bit_count > 0) {
                if (auto uid = decode_wiegand34(raw_bits, bit_count, config_.reverse_uid_bytes)) {
                    if (debouncer_.should_emit(*uid) && on_uid_) {
                        on_uid_(*uid);
                    }
                }
                raw_bits = 0;
                bit_count = 0;
            }
            continue;
        }

        const unsigned int count = ::gpiod_line_bulk_num_lines(&event_bulk);
        for (unsigned int i = 0; i < count; ++i) {
            gpiod_line* line = ::gpiod_line_bulk_get_line(&event_bulk, i);
            struct gpiod_line_event ev {};
            if (::gpiod_line_event_read(line, &ev) != 0) {
                continue;
            }
            if (ev.event_type != GPIOD_LINE_EVENT_FALLING_EDGE) {
                continue;
            }
            if (bit_count < 64) {
                raw_bits <<= 1U;
                if (line == d1_line) {
                    raw_bits |= 1ULL;
                }
                ++bit_count;
            }
        }
    }

    ::gpiod_line_release_bulk(&bulk);
    ::gpiod_chip_close(chip);
    active_.store(false);
#endif
}

}  // namespace greenup::rfid

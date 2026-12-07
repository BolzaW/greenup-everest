// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "GreenupRfidReader.hpp"

#include <everest/logging.hpp>

namespace module {

void GreenupRfidReader::init() {
    invoke_init(*p_token_provider);
}

void GreenupRfidReader::ready() {
    invoke_ready(*p_token_provider);

    const auto backend = greenup::rfid::parse_reader_backend(config.reader_type);
    if (backend == greenup::rfid::ReaderBackend::Disabled) {
        EVLOG_info << "GreenupRfidReader disabled by configuration";
        return;
    }

    auto on_uid = [this](const std::string& uid) {
        publish_rfid_uid(uid);
    };
    auto on_status = [](bool is_error, const std::string& msg) {
        if (is_error) {
            EVLOG_warning << msg;
        } else {
            EVLOG_info << msg;
        }
    };

    auto start_usb = [&]() {
        greenup::rfid::UsbAcmConfig cfg{};
        cfg.serial_port = config.serial_port;
        cfg.baud_rate = config.baud_rate;
        cfg.debounce_ms = config.debounce_ms;
        usb_reader_ = std::make_unique<greenup::rfid::UsbAcmRfidReader>(std::move(cfg), on_uid, on_status);
        usb_reader_->start();
    };

    auto start_wiegand = [&]() {
        greenup::rfid::WiegandGpioConfig cfg{};
        cfg.gpio_chip = config.gpio_chip;
        cfg.d0_gpio = config.wiegand_d0_gpio;
        cfg.d1_gpio = config.wiegand_d1_gpio;
        cfg.reverse_uid_bytes = config.wiegand_reverse_uid_bytes;
        cfg.debounce_ms = config.debounce_ms;
        wiegand_reader_ = std::make_unique<greenup::rfid::WiegandGpioReader>(std::move(cfg), on_uid, on_status);
        wiegand_reader_->start();
    };

    if (backend == greenup::rfid::ReaderBackend::UsbAcm) {
        start_usb();
    } else if (backend == greenup::rfid::ReaderBackend::WiegandGpio) {
        start_wiegand();
    } else {
        // Auto mode: prefer V02 USB CDC if present, else V01 Wiegand GPIO, else stay cleanly idle
        if (greenup::rfid::UsbAcmRfidReader::probe_device(config.serial_port)) {
            EVLOG_info << "Auto-detected Legrand V02 USB RFID reader on " << config.serial_port;
            start_usb();
        } else if (greenup::rfid::WiegandGpioReader::probe_chip(config.gpio_chip)) {
            EVLOG_info << "Auto-detected GPIO chip '" << config.gpio_chip << "' for Legrand V01 Wiegand-34 RFID reader";
            start_wiegand();
        } else {
            EVLOG_info << "No physical RFID reader detected (" << config.serial_port
                       << " / " << config.gpio_chip << ") — running cleanly without RFID hardware";
        }
    }
}

void GreenupRfidReader::shutdown() {
    if (usb_reader_) {
        usb_reader_->stop();
    }
    if (wiegand_reader_) {
        wiegand_reader_->stop();
    }
    invoke_shutdown(*p_token_provider);
}

void GreenupRfidReader::publish_rfid_uid(const std::string& uid) {
    if (!p_token_provider) {
        return;
    }

    types::authorization::ProvidedIdToken token{};
    token.id_token.value = uid;
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;

    EVLOG_info << "RFID badge detected: " << uid;
    p_token_provider->publish_provided_token(token);
}

} // namespace module

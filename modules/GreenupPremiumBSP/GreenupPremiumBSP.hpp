// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef GREENUP_PREMIUM_BSP_HPP
#define GREENUP_PREMIUM_BSP_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 3
//

#include "ld-ev.hpp"

// headers for provided interface implementations
#include <generated/interfaces/connector_lock/Implementation.hpp>
#include <generated/interfaces/evse_board_support/Implementation.hpp>
#include <generated/interfaces/powermeter/Implementation.hpp>

// headers for required interface implementations
#include <generated/interfaces/auth/Interface.hpp>

// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1
// insert your custom include headers here
#include "driver/GreenupController.hpp"
#include "driver/GreenupEnergyIntegrator.hpp"
#include "driver/GreenupStateMapper.hpp"
#include <memory>
// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1

namespace module {

struct Conf {
    std::string serial_port;
    std::string target_side;
    int baud_rate;
    int min_current_A;
    double nominal_voltage_V;
    bool three_phase;
    std::string dom_socket_mode;
    bool enable_rfid_led_feedback;
    int ocpp_connection_timeout_s;
    bool disable_bluetooth;
    bool enable_front_button_ocpp;
    std::string modbus_meter_mode;
    std::string modbus_baud_rate;
    std::string modbus_parity;
    int smart_charging_ramp_step_ms;
    int state_r_auto_reset_delay_s;
};

class GreenupPremiumBSP : public Everest::ModuleBase {
public:
    GreenupPremiumBSP() = delete;
    GreenupPremiumBSP(const ModuleInfo& info, std::unique_ptr<evse_board_supportImplBase> p_board_support,
                      std::unique_ptr<powermeterImplBase> p_powermeter,
                      std::unique_ptr<connector_lockImplBase> p_connector_lock,
                      std::unique_ptr<evse_board_supportImplBase> p_dom_board_support,
                      std::unique_ptr<powermeterImplBase> p_dom_powermeter,
                      std::unique_ptr<powermeterImplBase> p_grid_powermeter,
                      std::vector<std::unique_ptr<authIntf>> r_auth, Conf& config) :
        ModuleBase(info),
        p_board_support(std::move(p_board_support)),
        p_powermeter(std::move(p_powermeter)),
        p_connector_lock(std::move(p_connector_lock)),
        p_dom_board_support(std::move(p_dom_board_support)),
        p_dom_powermeter(std::move(p_dom_powermeter)),
        p_grid_powermeter(std::move(p_grid_powermeter)),
        r_auth(std::move(r_auth)),
        config(config){};

    const std::unique_ptr<evse_board_supportImplBase> p_board_support;
    const std::unique_ptr<powermeterImplBase> p_powermeter;
    const std::unique_ptr<connector_lockImplBase> p_connector_lock;
    const std::unique_ptr<evse_board_supportImplBase> p_dom_board_support;
    const std::unique_ptr<powermeterImplBase> p_dom_powermeter;
    const std::unique_ptr<powermeterImplBase> p_grid_powermeter;
    const std::vector<std::unique_ptr<authIntf>> r_auth;
    const Conf& config;

    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1
    // insert your public definitions here
    greenup::GreenupStateMapper& state_mapper();
    greenup::DomSocketMode dom_socket_mode() const {
        return dom_mode_;
    }
    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1

protected:
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1
    // insert your protected definitions here
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1

private:
    friend class LdEverest;
    void init();
    void ready();
    void shutdown();

    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
    // insert your private definitions here
    void publish_capabilities_for_identity(const greenup::ChargerIdentity& id);
    void handle_bsp_event(greenup::TargetSlot slot, greenup::BspEventKind ev);
    void handle_pp_ampacity(greenup::PpAmpacity pp);
    void handle_local_stop(greenup::TargetSlot slot);
    void handle_raise_error(const greenup::ErrorDescriptor& err);
    void handle_clear_error(const greenup::ErrorDescriptor& err);
    void publish_powermeter_snapshots();
    void subscribe_auth_status();

    greenup::DomSocketMode dom_mode_{greenup::DomSocketMode::Disabled};
    std::unique_ptr<greenup::GreenupStateMapper> mapper_;
    std::unique_ptr<greenup::GreenupEnergyIntegrator> energy_integrator_;
    std::unique_ptr<greenup::GreenupController> controller_;
    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
};

// ev@087e516b-124c-48df-94fb-109508c7cda9:v1
// insert other definitions here
// ev@087e516b-124c-48df-94fb-109508c7cda9:v1

} // namespace module

#endif // GREENUP_PREMIUM_BSP_HPP

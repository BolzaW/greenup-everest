// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "powermeterImpl.hpp"

namespace module {
namespace grid_powermeter {

void powermeterImpl::init() {
}

void powermeterImpl::ready() {
}

void powermeterImpl::shutdown() {
}

types::powermeter::TransactionStartResponse powermeterImpl::handle_start_transaction(
    types::powermeter::TransactionReq& /*value*/) {
    types::powermeter::TransactionStartResponse resp{};
    resp.status = types::powermeter::TransactionRequestStatus::NOT_SUPPORTED;
    resp.error = "Signed OCMF / Eichrecht transactions are not supported by Legrand Green'up grid meters";
    return resp;
}

types::powermeter::TransactionStopResponse powermeterImpl::handle_stop_transaction(
    std::string& /*transaction_id*/) {
    types::powermeter::TransactionStopResponse resp{};
    resp.status = types::powermeter::TransactionRequestStatus::NOT_SUPPORTED;
    resp.error = "Signed OCMF / Eichrecht transactions are not supported by Legrand Green'up grid meters";
    return resp;
}

} // namespace grid_powermeter
} // namespace module

// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "connector_lockImpl.hpp"

namespace module {
namespace connector_lock {

void connector_lockImpl::init() {
}

void connector_lockImpl::ready() {
}

void connector_lockImpl::shutdown() {
}

void connector_lockImpl::handle_lock() {
    mod->state_mapper().t2s_lock();
}

void connector_lockImpl::handle_unlock() {
    mod->state_mapper().t2s_unlock();
}

} // namespace connector_lock
} // namespace module

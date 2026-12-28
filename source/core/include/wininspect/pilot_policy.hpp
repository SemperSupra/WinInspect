// SPDX-License-Identifier: PolyForm-NC-1.0.0
#pragma once

#include "network_config.hpp"
#include <string_view>

namespace wininspect {

inline bool configure_pilot_network(NetworkConfig& net_cfg) {
    if (net_cfg.tls_port <= 0 || net_cfg.tls_port > 65535)
        return false;
    net_cfg.bind = {{"127.0.0.1", ADDR_FAMILY_IPV4}};
    net_cfg.http_port = 0;
    net_cfg.https_port = 0;
    net_cfg.enable_discovery = false;
    net_cfg.enable_mdns = false;
    net_cfg.enable_update_check = false;
    net_cfg.rendezvous.clear();
    return true;
}

inline bool pilot_method_allowed(std::string_view method) noexcept {
    return method == "daemon.health" ||
           method == "daemon.identity" ||
           method == "daemon.capabilities" ||
           method == "window.listTop" ||
           method == "window.getInfo";
}

}  // namespace wininspect

// NetworkManager.h
// Bare-metal lwIP network stack manager for Zynq EmacPs (GEM0).
// Supports both DHCP (when LWIP_DHCP=1 in BSP) and static IP assignment,
// monitors link/IP changes, and drives lwIP raw timers from the main loop.
//

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "lwip/netif.h"
#include "lwip/ip_addr.h"

class NetworkManager
{
public:
    typedef void (*StatusChangeCallback)(const char* ipStr, bool linkUp, bool dhcpPending, void* userData);

public:
    NetworkManager();

    // Initialize lwIP, Zynq GEM0 netif, and static/DHCP IP configuration.
    // Must be called after DisplayDriver::init() (GIC initialized) and before
    // DisplayDriver::enableInterrupts().
    bool init(StatusChangeCallback cb, void* userData);

    // Call periodically in the bare-metal main loop to drain Ethernet RX frames,
    // service lwIP timers, and detect link/IP changes.
    void poll();

    // Accessors
    struct netif*  getNetif()              { return &m_netif; }
    const uint8_t* getMacAddress() const   { return m_macAddr; }
    bool           isLinkUp() const        { return m_lastLinkUp; }
    bool           hasValidIp() const      { return m_lastIpAddr != 0; }
    bool           isDhcpPending() const   { return m_dhcpPending; }
    const char*    getIpString() const     { return m_ipStr; }

private:
    void applyStaticIp();
    void updateIpAndNotify(bool forceNotify);

private:
    struct netif         m_netif;
    uint8_t              m_macAddr[6];
    StatusChangeCallback m_cb;
    void*                m_userData;

    uint32_t             m_lastIpAddr;
    bool                 m_lastLinkUp;
    bool                 m_dhcpPending;
    uint32_t             m_dhcpStartMs;
    char                 m_ipStr[20];
};

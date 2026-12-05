// NetworkManager.cpp
// Bare-metal lwIP network stack manager for Zynq EmacPs (GEM0).
//

#include "NetworkManager.h"
#include "AppConfig.h"
#include "DisplayDriver.h"
#include "PerfStats.h"

#include <string.h>
#include <stdio.h>

extern "C" {
#include "xparameters.h"
#include "xil_printf.h"
#include "lwipopts.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
#include "lwip/etharp.h"
#include "lwip/priv/tcp_priv.h"
#if IP_REASSEMBLY
#include "lwip/ip4_frag.h"
#endif
#if LWIP_DHCP
#include "lwip/dhcp.h"
#endif
#include "netif/xadapter.h"
}

NetworkManager::NetworkManager()
    : m_cb(NULL)
    , m_userData(NULL)
    , m_lastIpAddr(0)
    , m_lastLinkUp(false)
    , m_dhcpPending(false)
    , m_dhcpStartMs(0)
{
    memset(&m_netif, 0, sizeof(m_netif));
    m_macAddr[0] = APP_MAC_ADDR_0;
    m_macAddr[1] = APP_MAC_ADDR_1;
    m_macAddr[2] = APP_MAC_ADDR_2;
    m_macAddr[3] = APP_MAC_ADDR_3;
    m_macAddr[4] = APP_MAC_ADDR_4;
    m_macAddr[5] = APP_MAC_ADDR_5;
    strcpy(m_ipStr, "0.0.0.0");
}

bool NetworkManager::init(StatusChangeCallback cb, void* userData)
{
    m_cb       = cb;
    m_userData = userData;

    xil_printf("[Net] Initializing lwIP stack...\r\n");
    lwip_init();

    ip_addr_t ipaddr;
    ip_addr_t netmask;
    ip_addr_t gw;

#if LWIP_DHCP
    IP4_ADDR(&ipaddr,  0, 0, 0, 0);
    IP4_ADDR(&netmask, 0, 0, 0, 0);
    IP4_ADDR(&gw,      0, 0, 0, 0);
#else
    IP4_ADDR(&ipaddr,  APP_STATIC_IP_0,      APP_STATIC_IP_1,      APP_STATIC_IP_2,      APP_STATIC_IP_3);
    IP4_ADDR(&netmask, APP_STATIC_NETMASK_0, APP_STATIC_NETMASK_1, APP_STATIC_NETMASK_2, APP_STATIC_NETMASK_3);
    IP4_ADDR(&gw,      APP_STATIC_GW_0,      APP_STATIC_GW_1,      APP_STATIC_GW_2,      APP_STATIC_GW_3);
#endif

    if (!xemac_add(&m_netif, &ipaddr, &netmask, &gw, m_macAddr, XPAR_XEMACPS_0_BASEADDR))
    {
        xil_printf("[Net] Error adding network interface (xemac_add failed)\r\n");
        return false;
    }

    netif_set_default(&m_netif);
    netif_set_up(&m_netif);

    // Sync initial physical link state
    eth_link_detect(&m_netif);

#if LWIP_DHCP
    xil_printf("[Net] Starting DHCP client...\r\n");
    dhcp_start(&m_netif);
    m_dhcpPending = true;
    m_dhcpStartMs = DisplayDriver::getTicksMs();
#else
    m_dhcpPending = false;
#endif

    updateIpAndNotify(true);
    return true;
}

void NetworkManager::applyStaticIp()
{
    ip4_addr_t ipaddr;
    ip4_addr_t netmask;
    ip4_addr_t gw;

    IP4_ADDR(&ipaddr,  APP_STATIC_IP_0,      APP_STATIC_IP_1,      APP_STATIC_IP_2,      APP_STATIC_IP_3);
    IP4_ADDR(&netmask, APP_STATIC_NETMASK_0, APP_STATIC_NETMASK_1, APP_STATIC_NETMASK_2, APP_STATIC_NETMASK_3);
    IP4_ADDR(&gw,      APP_STATIC_GW_0,      APP_STATIC_GW_1,      APP_STATIC_GW_2,      APP_STATIC_GW_3);

    netif_set_addr(&m_netif, &ipaddr, &netmask, &gw);
}

void NetworkManager::updateIpAndNotify(bool forceNotify)
{
    uint32_t curIp   = ip4_addr_get_u32(netif_ip4_addr(&m_netif));
    bool     curLink = netif_is_link_up(&m_netif) ? true : false;

#if LWIP_DHCP
    if (m_dhcpPending)
    {
        if (curIp != 0U)
        {
            m_dhcpPending = false;
            xil_printf("[Net] DHCP lease acquired\r\n");
            forceNotify = true;
        }
        else if ((DisplayDriver::getTicksMs() - m_dhcpStartMs) >= APP_DHCP_TIMEOUT_MS)
        {
            xil_printf("[Net] DHCP timeout, falling back to static IP\r\n");
            dhcp_stop(&m_netif);
            m_dhcpPending = false;
            applyStaticIp();
            curIp = ip4_addr_get_u32(netif_ip4_addr(&m_netif));
            forceNotify = true;
        }
    }
    else if (!m_lastLinkUp && curLink)
    {
        // Restart DHCP when Ethernet cable is reconnected
        xil_printf("[Net] Link restored, restarting DHCP...\r\n");
        ip4_addr_t zero;
        IP4_ADDR(&zero, 0, 0, 0, 0);
        netif_set_addr(&m_netif, &zero, &zero, &zero);
        dhcp_start(&m_netif);
        m_dhcpPending = true;
        m_dhcpStartMs = DisplayDriver::getTicksMs();
        curIp = 0U;
        forceNotify = true;
    }
#endif

    if (forceNotify || curIp != m_lastIpAddr || curLink != m_lastLinkUp)
    {
        m_lastIpAddr = curIp;
        m_lastLinkUp = curLink;

        const char* formatted = ip4addr_ntoa(netif_ip4_addr(&m_netif));
        if (formatted != NULL)
        {
            strncpy(m_ipStr, formatted, sizeof(m_ipStr) - 1);
            m_ipStr[sizeof(m_ipStr) - 1] = '\0';
        }
        else
        {
            strcpy(m_ipStr, "0.0.0.0");
        }

        xil_printf("[Net] Link=%s, IP=%s%s\r\n",
                   m_lastLinkUp ? "UP" : "DOWN",
                   m_ipStr,
                   m_dhcpPending ? " (DHCP pending)" : "");

        if (m_cb)
            m_cb(m_ipStr, m_lastLinkUp, m_dhcpPending, m_userData);
    }
}

void NetworkManager::poll()
{
    // Drain received Ethernet frames into lwIP (bounded per iteration for UI responsiveness)
    uint32_t rxPkts = 0;
    for (int i = 0; i < APP_ETH_POLL_MAX_PACKETS; ++i)
    {
        int n = xemacif_input(&m_netif);
        if (n == 0)
            break;
        rxPkts += static_cast<uint32_t>(n);
    }
#if APP_ENABLE_PERF_STATS
    if (rxPkts > 0)
        PerfStats::addEthPackets(rxPkts);
#else
    (void)rxPkts;
#endif

    // Service lwIP raw timers driven by the 1ms SCU timer flags
    if (DisplayDriver::consumeTcpFastTmrFlag())
    {
        tcp_fasttmr();
    }

    if (DisplayDriver::consumeTcpSlowTmrFlag())
    {
        tcp_slowtmr();
        // Workaround for Zynq EmacPs RX stall errata (SI# 692601)
        xemacpsif_resetrx_on_no_rxdata(&m_netif);
#if LWIP_DHCP
        dhcp_fine_tmr();
#endif
    }

    if (DisplayDriver::consumeSecTmrFlag())
    {
        etharp_tmr();
#if IP_REASSEMBLY
        ip_reass_tmr();
#endif
        eth_link_detect(&m_netif);
    }

    if (DisplayDriver::consumeMinTmrFlag())
    {
#if LWIP_DHCP
        dhcp_coarse_tmr();
#endif
    }

    // Reflect any dynamic IP or link status change to the UI
    updateIpAndNotify(false);
}

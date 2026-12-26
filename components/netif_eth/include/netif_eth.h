#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start internal EMAC + IP101 PHY, DHCP client and mDNS (hostname from Kconfig). */
esp_err_t netif_eth_start(void);
bool netif_eth_has_ip(void);
/** Write dotted IPv4 (or "0.0.0.0") into buf. */
void netif_eth_get_ip(char *buf, size_t len);

typedef enum {
    NETIF_ETH_ACQUIRING = 0,    /* link up (or not known yet, right after the start), no address */
    NETIF_ETH_NO_LINK,
    NETIF_ETH_FAILED,           /* netif_eth_start() failed */
    NETIF_ETH_READY,
} netif_eth_status_t;
/** State of the connection now; the address goes to ip (all 0 unless NETIF_ETH_READY). */
netif_eth_status_t netif_eth_status(uint8_t ip[4]);
/** Name of this device for a browser on the same network: "<hostname>.local" (mDNS renames it when the name is taken). */
void netif_eth_hostname(char *buf, size_t len);
/** fn is called (event loop or timer task) after the state or the address changed. Set it before netif_eth_start(). */
void netif_eth_set_notify(void (*fn)(void));

#ifdef __cplusplus
}
#endif

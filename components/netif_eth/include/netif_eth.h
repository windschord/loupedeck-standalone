#pragma once
#include <stdbool.h>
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

#ifdef __cplusplus
}
#endif

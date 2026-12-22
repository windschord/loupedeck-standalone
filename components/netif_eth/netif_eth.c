#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy_ip101.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "mdns.h"
#include "netif_eth.h"

static const char *TAG = "netif_eth";

static esp_netif_t *s_netif;
static volatile bool s_has_ip;
static esp_ip4_addr_t s_ip;

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    switch (id) {
    case ETHERNET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "link up");
        break;
    case ETHERNET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "link down");
        s_has_ip = false;
        break;
    default:
        break;
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
    s_ip = ev->ip_info.ip;
    s_has_ip = true;
    ESP_LOGI(TAG, "got ip " IPSTR " (hostname %s)", IP2STR(&s_ip), CONFIG_LDP_HOSTNAME);
}

/* REQ-0008: mDNS host name loupedeck-standalone.local */
static esp_err_t start_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        return err;
    }
    mdns_hostname_set(CONFIG_LDP_HOSTNAME);
    mdns_instance_name_set("Loupedeck P4");
    return mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
}

/* REQ-0008: Ethernet with an IP address from DHCP */
esp_err_t netif_eth_start(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_init());
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&cfg);
    if (!s_netif) {
        return ESP_ERR_NO_MEM;
    }
    esp_netif_set_hostname(s_netif, CONFIG_LDP_HOSTNAME);

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = CONFIG_LDP_ETH_MDC_GPIO;
    emac_cfg.smi_gpio.mdio_num = CONFIG_LDP_ETH_MDIO_GPIO;
    /* PHY drives REF_CLK, the P4 only receives it (GPIO50). The data pins (TX_EN 49, TXD0/1 34/35, CRS_DV 28,
     * RXD0/1 29/30) are the P4 defaults of ETH_ESP32_EMAC_DEFAULT_CONFIG() and match the Waveshare board. */
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.clock_config.rmii.clock_gpio = CONFIG_LDP_ETH_RMII_CLK_GPIO; /* int in IDF v6 */

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = CONFIG_LDP_ETH_PHY_ADDR;
    phy_cfg.reset_gpio_num = CONFIG_LDP_ETH_PHY_RST_GPIO;
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    if (!mac || !phy) {
        ESP_LOGE(TAG, "MAC/PHY create failed");
        return ESP_FAIL;
    }

    esp_eth_handle_t eth = NULL;
    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_err_t err = esp_eth_driver_install(&eth_cfg, &eth);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver install: %s", esp_err_to_name(err));
        return err;
    }
    esp_netif_attach(s_netif, esp_eth_new_netif_glue(eth));

    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL));

    err = start_mdns();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns: %s", esp_err_to_name(err));
    }
    return esp_eth_start(eth);
}

bool netif_eth_has_ip(void)
{
    return s_has_ip;
}

void netif_eth_get_ip(char *buf, size_t len)
{
    if (s_has_ip) {
        snprintf(buf, len, IPSTR, IP2STR(&s_ip));
    } else {
        snprintf(buf, len, "0.0.0.0");
    }
}

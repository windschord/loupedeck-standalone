#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy_ip101.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "mdns.h"
#include "netif_eth.h"

static const char *TAG = "netif_eth";

#define LINK_WAIT_MS 5000   /* the link takes a few seconds to come up: do not report a missing cable before */

static esp_netif_t *s_netif;
static volatile bool s_has_ip;
static esp_ip4_addr_t s_ip;
static volatile bool s_link, s_link_waited, s_failed;
static void (*s_notify)(void);

static void notify(void)
{
    if (s_notify) {
        s_notify();
    }
}

static void on_link_waited(void *arg)
{
    (void)arg;
    s_link_waited = true;
    notify();
}

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    switch (id) {
    case ETHERNET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "link up");
        s_link = true;
        notify();
        break;
    case ETHERNET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "link down");
        s_link = false;
        s_link_waited = true;
        s_has_ip = false;
        notify();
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
    notify();
}

/* The lease ended while the link stayed up: without this the old address would be reported for ever. */
static void on_lost_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    ESP_LOGW(TAG, "lost ip");
    s_has_ip = false;
    notify();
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
static esp_err_t start(void)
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
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_lost_ip, NULL));

    err = start_mdns();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns: %s", esp_err_to_name(err));
    }
    return esp_eth_start(eth);
}

esp_err_t netif_eth_start(void)
{
    const esp_timer_create_args_t args = { .callback = on_link_waited, .name = "eth_link" };
    esp_timer_handle_t t = NULL;
    if (esp_timer_create(&args, &t) != ESP_OK || esp_timer_start_once(t, LINK_WAIT_MS * 1000) != ESP_OK) {
        s_link_waited = true;
    }
    esp_err_t err = start();
    if (err != ESP_OK) {
        s_failed = true;
        notify();
    }
    return err;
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

/* REQ-0036 */
netif_eth_status_t netif_eth_status(uint8_t ip[4])
{
    memset(ip, 0, 4);
    if (s_failed) {
        return NETIF_ETH_FAILED;
    }
    if (!s_link) {
        return s_link_waited ? NETIF_ETH_NO_LINK : NETIF_ETH_ACQUIRING;
    }
    /* Ask the stack: IP_EVENT_ETH_LOST_IP comes up to two minutes after the lease ended. */
    esp_netif_ip_info_t info;
    if (!s_has_ip || esp_netif_get_ip_info(s_netif, &info) != ESP_OK || info.ip.addr == 0) {
        return NETIF_ETH_ACQUIRING;
    }
    ip[0] = esp_ip4_addr1(&info.ip);
    ip[1] = esp_ip4_addr2(&info.ip);
    ip[2] = esp_ip4_addr3(&info.ip);
    ip[3] = esp_ip4_addr4(&info.ip);
    return NETIF_ETH_READY;
}

void netif_eth_hostname(char *buf, size_t len)
{
    char name[MDNS_NAME_BUF_LEN];
    snprintf(buf, len, "%s.local", mdns_hostname_get(name) == ESP_OK ? name : CONFIG_LDP_HOSTNAME);
}

void netif_eth_set_notify(void (*fn)(void))
{
    s_notify = fn;
}

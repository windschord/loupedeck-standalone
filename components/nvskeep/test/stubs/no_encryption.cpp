/* Host-test stub: the encrypted NVS is not used, and not part of the library's host build */
#include <cstdlib>
#include "nvs_partition_manager.hpp"
esp_err_t nvs::NVSPartitionManager::secure_init_partition(const char *, nvs_sec_cfg_t *) { std::abort(); }

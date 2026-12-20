// SPDX-License-Identifier: MIT
#pragma once
#define CONFIG_NO_STDOUT_DEBUG
#define CONFIG_NO_WPA_MSG
#define CONFIG_NO_HOSTAPD_LOGGER
#define CONFIG_NO_RANDOM_POOL
#define CONFIG_CRYPTO_INTERNAL
#define CONFIG_SHA256
#define CONFIG_ECC
#define CONFIG_SAE
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA) || defined(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
#define CONFIG_OWE
#define CONFIG_SHA384
#define CONFIG_SHA512
#endif
#ifndef CONFIG_CEDARMAC_STA_NO_FT
#define CONFIG_IEEE80211R
#define CONFIG_IEEE80211R_AP
#endif

#ifdef ESP_PLATFORM
#include <sys/param.h>
#include <endian.h>
#include <byteswap.h>
#ifndef __BYTE_ORDER
#define __BYTE_ORDER __BYTE_ORDER__
#endif
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN __ORDER_LITTLE_ENDIAN__
#endif
#ifndef __BIG_ENDIAN
#define __BIG_ENDIAN __ORDER_BIG_ENDIAN__
#endif
// FreeRTOS also provides a list.h. Always select hostap's list type here.
#include "utils/includes.h"
#include "utils/common.h"
#undef LIST_H
#include "utils/list.h"
#endif

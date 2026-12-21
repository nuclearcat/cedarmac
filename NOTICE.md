# CedarMAC notices and acknowledgments

CedarMAC’s own code is available under the [MIT License](LICENSE).
The notices below cover the projects that informed this work and the
third-party components used to build and test it.

## Acknowledgments

CedarMAC was inspired by [ESP32 OpenMAC](https://github.com/esp32-open-mac/esp32-open-mac),
the work of [Jasper Devreker](https://github.com/redfast00) and
[Simon Neuenhausen](https://github.com/Frostie314159).
[Nicolas Sauzede](https://github.com/nsauzede) contributed a
[correction to the register map](https://github.com/esp32-open-mac/esp32-open-mac/commit/6c15555418231c5d2cc0e5a8d3107e6faac2fb81).
The [project notes](https://esp32-open-mac.be/), the
[ESP32 peripheral register map](https://github.com/esp-rs/esp-pacs/blob/main/esp32/src/wifi.rs)
and measurements with Espressif's driver informed the hardware work.

<details>
<summary>Original project copyright and MIT license</summary>

```text
MIT License

Copyright (c) 2023 "The esp32-open-mac project"

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

</details>

## ESP-IDF

The build uses [ESP-IDF v6.1.1](https://github.com/espressif/esp-idf/tree/v6.1.1)
as an external SDK. It supplies the system services, networking stack and
the ESP32 PHY and RTC libraries. The [Apache License 2.0](ESP-IDF-LICENSE.txt)
is reproduced from the SDK's `LICENSE`. The PHY and Wi-Fi library distributions
carry the same license text. CedarMAC excludes the stock Wi-Fi MAC and
supplicant archives from the firmware. The separate
[ESP-NOW reference peer](tests/espnow_peer/) runs Espressif's standard
Wi-Fi stack on a second board for interoperability testing.

The experimental [Classic Bluetooth scheduler](docs/integration.md#optional-classic-scheduler)
links the installed SDK's proprietary `libcoexist.a` for radio arbitration.
`CONFIG_CEDARMAC_BT_COEX` is off by default.

- ESP-IDF and ESP32 PHY support © 2015–2026 Espressif Systems (Shanghai) CO LTD.
- The API build compiles the [regulatory data](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/regulatory/esp_wifi_regulatory.c)
  from the installed SDK, © 2025–2026 Espressif Systems (Shanghai) CO LTD, Apache-2.0.
- SAE uses ESP-IDF's [Mbed TLS adapters](https://github.com/espressif/esp-idf/tree/v6.1.1/components/wpa_supplicant/esp_supplicant/src/crypto)
  `crypto_mbedtls-bignum.c`, `crypto_mbedtls-ec.c` and their headers,
  © 2015–2026 Espressif Systems (Shanghai) CO LTD, Apache-2.0.
- FreeRTOS Kernel and its Xtensa port include changes by Espressif.
- [lwIP](https://savannah.nongnu.org/projects/lwip/) provides the TCP/IP stack.
- The TLSF allocator © 2006–2016 Matthew Conte uses the
  [BSD 3-Clause license](https://spdx.org/licenses/BSD-3-Clause.html).
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) and
  [TF-PSA-Crypto](https://github.com/Mbed-TLS/TF-PSA-Crypto) offer Apache 2.0
  as a license option.

<details>
<summary>FreeRTOS Kernel and Xtensa port</summary>

```text
Copyright (C) 2015-2019 Cadence Design Systems, Inc.
Copyright (C) 2021 Amazon.com, Inc. or its affiliates.  All Rights Reserved.

MIT License

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

</details>

<details>
<summary>lwIP copyright and license</summary>

```text
Copyright (c) 2001, 2002 Swedish Institute of Computer Science.
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. The name of the author may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
OF SUCH DAMAGE.
```

</details>

## Hostap and test data

The [Hostap project](https://w1.fi/) supplies the source-built WPA supplicant,
hostapd authenticator and cryptographic routines. The build uses the
[pinned release](tools/prepare_wpa.py) and [selected sources](components/cedarmac_wpa/sources.txt).
The Linux tests use the system's [OpenSSL](https://openssl-library.org/)
library through hostap's elliptic curve and big-number adapter and directly
to generate an independent ESP-NOW test frame. The ESP32 firmware uses
the Mbed TLS adapters listed above for SAE.
The [FreeBSD test vectors](tests/vectors.h) retain their own notice and are
used only in host tests.

The [SmartConfig test vectors](tests/esptouch_vectors.h) use synthetic
settings and packet sizes generated by Espressif’s
[ESPTouch Android sender](https://github.com/EspressifApp/EsptouchForAndroid/tree/370face1de6f22bfd9fc70abfc9e31d13c228d56).
The [AirKiss fixtures](tests/airkiss_vectors.h) use synthetic settings and
packet sizes generated by [Tencent Cloud’s AirKiss sender 3.0.118](https://www.npmjs.com/package/qcloud-iotexplorer-appdev-plugin-wificonf-airkiss/v/3.0.118).
Both senders serve as interoperability references. CedarMAC builds the
receiver from C sources and uses Hostap’s AES-CBC routine for encrypted
ESPTouch v2. The optional [Linux sender](tools/esptouch_v2.py) uses
Python’s [cryptography](https://cryptography.io/) package for encryption.
Its [interoperability test](tests/esptouch_sender_test.py) compares the
UDP sizes with the Android fixture above.

<details>
<summary>wpa_supplicant and hostapd copyright and license</summary>

```text
wpa_supplicant and hostapd
--------------------------

Copyright (c) 2002-2026, Jouni Malinen <j@w1.fi> and contributors
All Rights Reserved.

These programs are licensed under the BSD license (the one with
advertisement clause removed).

If you are submitting changes to the project, please see CONTRIBUTIONS
file for more instructions.


This package may include either wpa_supplicant, hostapd, or both. See
README file respective subdirectories (wpa_supplicant/README or
hostapd/README) for more details.

Source code files were moved around in v0.6.x releases and compared to
earlier releases, the programs are now built by first going to a
subdirectory (wpa_supplicant or hostapd) and creating build
configuration (.config) and running 'make' there (for Linux/BSD/cygwin
builds).


License
-------

This software may be distributed, used, and modified under the terms of
BSD license:

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. Neither the name(s) of the above-listed copyright holder(s) nor the
   names of its contributors may be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

</details>

## Trademarks

ESP32 identifies the supported chip family. It is a
[registered trademark of Espressif Systems (Shanghai) Co., Ltd. in Canada](https://ised-isde.canada.ca/cipo/trademark-search/2034854).
CedarMAC is an independent project.

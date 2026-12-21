# Use CedarMAC in an ESP-IDF application

For the original ESP32 with ESP-IDF v6.1.1, point your project at this
checkout's `components` directory. Keep your own `app_main`. In your
application component, declare `PRIV_REQUIRES esp_wifi` or add `esp_wifi`
to the existing requirements.

## Build from source

Activate ESP-IDF, then run this in the application directory. Adjust
`CEDAR` if you cloned CedarMAC somewhere else.

```sh
CEDAR="$PWD/../cedarmac"
if [ -f sdkconfig ] && [ ! -e sdkconfig.cedar ]; then
    cp sdkconfig sdkconfig.cedar
fi
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" \
    -D EXTRA_COMPONENT_DIRS="$CEDAR/components" build
```

The first build starts with a copy of your existing project settings.
If there is no `sdkconfig`, ESP-IDF starts from your project's defaults.
If you use a custom configuration file, copy that file instead. Keep
`sdkconfig.cedar` and `build-cedar/` out of version control if they contain
private settings. Later builds reuse the CedarMAC configuration. Review
driver-specific options with `idf.py -B build-cedar menuconfig`.

For a permanent project setting, append the directory before `project(...)`
in the application's top-level `CMakeLists.txt`. This preserves any other
component directories.

```cmake
list(APPEND EXTRA_COMPONENT_DIRS "/absolute/path/to/cedarmac/components")
```

ESP-IDF [selects the local `esp_wifi` component](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/build-system.html#multiple-components-with-the-same-name).
Remove any competing project-local `components/esp_wifi` override.
Use separate build directories and sdkconfig files when switching drivers.
The first source build downloads and verifies the pinned hostap sources.
The build prints `CedarMAC link check passed` after checking the linker map.

## Porting an existing project

Compare the original project settings with CedarMAC's generated header
after configuration. You can run this even if the application fails to
link. Replace `sdkconfig.defaults` with the original stock `sdkconfig`
to check a saved configuration. For layered defaults, pass the files
in application order.

```sh
python "$CEDAR/tools/check_wifi_config.py" build-cedar sdkconfig.defaults
```

The checker compares `CONFIG_ESP_WIFI_*` booleans and
`CONFIG_ESP_COEX_POWER_MANAGEMENT`. It exits with status 1 for a settings
difference. It follows the SDK's generated aliases and treats an absent
switch as off. It skips strings, including SSIDs and passwords.
When coexistence power management is enabled, a separate advisory
flags the missing `esp_wifi_coex_pwr_configure()` definition even if the
switch matches. This advisory alone leaves the exit status at zero.

Review warnings about unknown settings and check the resulting
`sdkconfig.cedar`. CedarMAC accepts the SDK names for MBO and radio
measurements through `components/esp_wifi/sdkconfig.rename`. Each pair
uses one switch. Both [ESP-IDF roaming examples](idf-compatibility.md#sdk-examples)
now start with their own defaults. For a project previously configured
with CedarMAC, check the saved values or use a fresh configuration.

| Application requirement | CedarMAC setting or action |
| --- | --- |
| `sta.mbo_enabled` | `CONFIG_ESP_WIFI_MBO_SUPPORT=y` enables [`CONFIG_CEDARMAC_MBO`](api.md#multi-band-operation) for 2.4 GHz. |
| 802.11k measurements | `CONFIG_ESP_WIFI_RRM_SUPPORT=y` enables `CONFIG_CEDARMAC_RRM_MEASUREMENTS` for [link and serving-BSS beacon measurements](api.md#link-and-beacon-measurements). |
| 802.11k/v/r | Set [`sta.rm_enabled`](api.md#neighbor-reports), [`sta.btm_enabled`](api.md#bss-transition-management) and [`sta.ft_enabled`](api.md#fast-transitions) as needed. |
| [SmartConfig](smartconfig.md) | Enable `CONFIG_CEDARMAC_SMARTCONFIG=y` in the full build. The stock `wifi/smart_config` example otherwise fails to link. |
| [Persistent profiles](api.md#flash-storage) | Enable `CONFIG_CEDARMAC_NVS=y` and initialize NVS. `CONFIG_ESP_WIFI_NVS_ENABLED=y` alone leaves profiles in RAM. Reprovision or migrate profiles explicitly. CedarMAC uses `cedarmac/wifi` and leaves stock `nvs.net80211` settings alone. |
| [Enhanced Open](api.md#enhanced-open) | Use the SDK options `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA=y` and `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP=y` for the roles you need. |
| [Beacon resampling or coexistence power control](idf-compatibility.md#conditional-wi-fi-calls) | Use stock ESP-IDF if the application requires either function. Check the generated configuration for resampling even when the example builds. |

`CONFIG_ESP_WIFI_11KV_SUPPORT`, `CONFIG_ESP_WIFI_WNM_SUPPORT` and
`CONFIG_ESP_WIFI_11R_SUPPORT` let applications guard their own code.
These switches leave negotiation to the station profile. A station-only
build that omits FT also disables the 11r switch. To enable measurements
explicitly, set the RRM switch even when 11k/v is enabled.

CedarMAC lacks the stock `CONFIG_ESP_WIFI_SCAN_CACHE` and
`CONFIG_ESP_WIFI_ENABLE_ROAMING_APP`. Review [how the application initiates
a roam](api.md#request-a-roam). `CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n` alone
keeps the full CedarMAC build. For a smaller image, check the
[station-only restrictions](#station-only-build) first.

Check conditional compilation too. CedarMAC leaves `CONFIG_ESP_WIFI_ENABLED`
undefined. For example, the [ESP-IDF console](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/system/console/advanced/main/console_example_main.c#L105-L107)
uses this flag to decide whether to register Wi-Fi commands. Verify that
the commands or features you expect are present after the build.

## Station-only build

For a product that only joins a network, enable **Component config →
CedarMAC Wi-Fi → Build only the ESP-IDF Wi-Fi station** or add
`CONFIG_CEDARMAC_STA_ONLY=y` to the project's `sdkconfig.defaults` before
the first build. Keep using `WIFI_INIT_CONFIG_DEFAULT()` and `WIFI_MODE_STA`.
The normal build still includes all roles.

By default the station keeps WPA, WPA2, WPA3, scanning, roaming, HT and power saving.
Enable `CONFIG_CEDARMAC_STA_NO_FT=y` in a station-only build to omit
the 802.11r supplicant. A configuration with `sta.ft_enabled` then
returns `ESP_ERR_NOT_SUPPORTED`. Use an ordinary association on networks
that also advertise a supported non-FT authentication method.

For a dedicated WPA2 network, `CONFIG_CEDARMAC_STA_NO_SAE=y`
omits the WPA3-Personal exchange. This switch is independent of
`CONFIG_CEDARMAC_STA_NO_FT`. With SAE omitted, WPA3 thresholds and
explicit SAE password derivation settings return `ESP_ERR_NOT_SUPPORTED`.
Scans still identify WPA3. The station skips APs that advertise SAE,
including WPA2/WPA3 transition networks, even with a WPA2 minimum.
Both switches default off. Build an application and its prebuilt
driver with matching settings.

You can still enable [link quality](api.md#live-link-quality),
[multi-SSID scanning](api.md#multi-ssid-scans) and
[joining from a scan](api.md#connect-from-a-scan-result). The DHCP client
works with `CONFIG_LWIP_DHCPS=n` if the rest of the app needs no server.

| Omitted feature | What the application sees |
| --- | --- |
| SoftAP, APSTA and null mode | `esp_wifi_set_mode()` returns `ESP_ERR_WIFI_MODE` for any mode except STA. The default AP netif helper returns `NULL`. |
| Promiscuous reception, CSI, raw TX and application off-channel requests | The Wi-Fi functions still link. Valid requests on a started station return `ESP_ERR_NOT_SUPPORTED`. |
| ESP-NOW and experimental IBSS | No entry points. Exclude calls at build time or use the full driver. |

Rebuild precompiled libraries with the same options as the application.
Run `python tests/idf_api_check.py build-cedar` from the CedarMAC checkout
with the path to the application's build directory. It checks the public
symbols, including the absence of ESP-NOW in this configuration.

### Station protocol costs

These are measurements of the [footprint application](../tests/footprint/README.md)
on two M5StickC Plus2 boards. They use the driver from `72454da`
and its parents, ESP-IDF v6.1.1, `-Os`, a 160 MHz station and the
socket reader on CPU 1. The stock WPA2 AP used channel 1 at 240 MHz.
Power saving was off. Each profile completed three runs of DHCP,
two UDP rates, TCP, reconnect and a second TCP exchange. Use the
listed profile with `tests/footprint/build.sh` and the runner's
`--runs 3 --json` option. The final row uses a matching prebuilt
archive of the compact profile.

The first three columns after the profile are the app binary size
and the used DRAM and IRAM in `python -m esp_idf_size --format json2`
on the ELF map. Heap is median free internal byte-addressable memory
after DHCP. All sizes are bytes. TCP is median received Mbit/s.

| Profile | App image | DRAM | IRAM | Heap | TCP |
| --- | ---: | ---: | ---: | ---: | ---: |
| `stock-os-core1` | 668,128 | 42,442 | 79,327 | 219,828 | 14.00 |
| `full-os-core1` | 510,736 | 83,720 | 51,275 | 180,332 | 22.28 |
| `sta10-os-core1` | 436,880 | 70,798 | 51,223 | 193,252 | 22.31 |
| `sta4-os-core1` | 436,880 | 51,910 | 51,223 | 212,072 | 22.72 |
| `sta4-noft-os-core1` | 426,224 | 51,910 | 51,223 | 212,328 | 21.07 |
| `sta4-nosae-os-core1` | 395,424 | 51,894 | 51,223 | 212,088 | 22.04 |
| `sta4-compact-os-core1` | 384,224 | 51,894 | 51,223 | 212,344 | 21.00 |
| Compact prebuilt | 384,560 | 51,886 | 51,223 | 212,352 | 23.64 |

Omitting both protocols saved **52,656 bytes of flash** and
272 bytes of heap after DHCP relative to `sta4-os-core1`. Shrinking
the receive ring from ten to four had the larger heap effect, freeing
18,820 bytes. At the 8 and 16 Mbit/s targets the stations received
179,977 unique datagrams out of 179,977 successful sends.
The AP rejected 23 sends during the higher-rate SAE-free, FT-enabled runs.
The TCP results describe these short runs in one radio environment.
They do not establish that removing protocol support improves throughput.

### Receive buffers

`CONFIG_CEDARMAC_RX_BUFFERS` selects 4–10 DMA buffers in a station-only
build. The default is 10. Keep `static_rx_buf_num` at the value set by
`WIFI_INIT_CONFIG_DEFAULT()`. Changing it at runtime cannot resize the
DMA ring.

| Buffers | Static DRAM saved vs. 10 | Back-to-back maximum completions |
| ---: | ---: | ---: |
| 10 | 0 B | 3 |
| 6 | 12,592 B | 2 |
| 4 | 18,888 B | 1 |

Each slot uses 3,136 bytes plus a 12-byte descriptor. Four-address
frames add 8 bytes per slot. A maximum receive completion occupies
three slots, so even four slots leave the maximum frame size unchanged.
Fewer slots leave less time to drain a burst before hardware runs out
of space. Keep ten if other tasks can delay the driver. Test a smaller
ring with your expected traffic and worst-case CPU load.

## Compare build sizes

These comparisons use the [unchanged ESP-IDF v6.1.1 station example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/getting_started/station)
on the original ESP32, 4 MB DIO flash and CedarMAC `d8d06fe`. The
stock example disables SoftAP by default. All sizes are in bytes.

With `-Os`, switching from the full driver to the ten-buffer
station saved **76,160 bytes of flash** and **8,842 bytes of static
DRAM**. Reducing the DMA ring to four buffers freed another 18,888
bytes without changing the image size or IRAM use. The
[six size-optimized builds](../BENCHMARKS.md#firmware-size-and-ram)
include both stock configurations and the cost of running RX from IRAM.

Enabling [NVS persistence](api.md#flash-storage) in the full `-Og`
build grew the app image from 601,408 to 603,584 bytes (+2,176).
Static DRAM and IRAM usage stayed the same. The example already
initializes NVS. Applications adding NVS for the first time can see
different costs.

Static DRAM includes the DMA buffers. The drivers also allocate
memory at startup and while connected. The full driver now allocates
its [callback buffer](monitor.md#application-interface) only when requested.
Use the [two-board heap and throughput test](../tests/footprint/README.md)
to measure free heap under load.

<details>
<summary>Default and performance builds</summary>

| Optimization | Build | App image | Static DRAM | IRAM |
| --- | --- | ---: | ---: | ---: |
| `-Og` | Stock ESP-IDF | 717,824 | 37,431 | 87,647 |
| `-Og` | Stock ESP-IDF with SoftAP | 776,064 | 37,615 | 87,735 |
| `-Og` | Full CedarMAC | 601,408 | 74,627 | 59,503 |
| `-Og` | CedarMAC station, 10 buffers | 513,664 | 65,799 | 59,451 |
| `-Og` | CedarMAC station, 4 buffers | 513,648 | 46,911 | 59,451 |
| `-O2` | Stock ESP-IDF | 699,648 | 37,067 | 84,591 |
| `-O2` | Stock ESP-IDF with SoftAP | 756,144 | 37,251 | 84,679 |
| `-O2` | Full CedarMAC | 586,080 | 74,255 | 70,643 |
| `-O2` | CedarMAC station, 10 buffers | 493,056 | 65,427 | 69,735 |
| `-O2` | CedarMAC station, 4 buffers | 493,072 | 46,539 | 69,759 |
| `-O2` | CedarMAC station, 4 buffers, RX and TX in flash | 492,176 | 46,539 | 56,299 |
| `-O2` | CedarMAC station, 4 buffers, only RX in IRAM | 492,784 | 46,539 | 65,731 |
| `-O2` | CedarMAC station, 4 buffers, only TX in IRAM | 492,544 | 46,539 | 60,391 |

At `-O2`, [both IRAM options](#instruction-ram) default to on.
The four-buffer build saved 884 bytes of IRAM over full CedarMAC.
Switching both options off saved a further 13,460 bytes of IRAM.
The smaller ring can change code generation slightly.

</details>

To reproduce, activate an unpatched ESP-IDF v6.1.1 checkout and run
any of these commands from the CedarMAC root. Each needs a new output
directory. No board or private network settings are needed.

```sh
python tools/station_sizes.py build-size --optimization size
python tools/station_sizes.py build-default
python tools/station_sizes.py build-perf --optimization perf
```

The [script](../tools/station_sizes.py) exports the example from Git,
checks the effective settings and linked Wi-Fi libraries, then measures
`wifi_station.bin` including padding. The application image excludes
the bootloader and partition table. The DRAM and IRAM columns use
`esp_idf_size --format json2` on the matching link map. Optimization
flags apply to code compiled from source. Vendor archives stay precompiled.

### Instruction RAM

Run `idf.py -B build-cedar menuconfig` and open **Component config →
CedarMAC Wi-Fi**. Both switches default to on with **Optimize for
performance** (`-O2`) and off otherwise. They work independently with
source builds and prebuilt libraries.

| Switch | Functions moved from flash | Extra IRAM |
| --- | --- | ---: |
| **Run station receive functions from IRAM**<br>`CONFIG_CEDARMAC_RX_IRAM_OPT` | Reception, reordering and decryption | 9,432 bytes |
| **Run station transmit functions from IRAM**<br>`CONFIG_CEDARMAC_TX_IRAM_OPT` | Transmission, aggregation and encryption | 4,092 bytes |

Each row compares one switch with both off in the four-buffer station
example at `-O2`. Enabling both added 13,460 bytes. The costs depend
on what else the compiler puts in IRAM. With `-Os`, moving just the
RX functions to IRAM added 7,884 bytes of IRAM and 816 bytes to the
image. Static DRAM stayed the same in both comparisons.
Check your link map for the exact cost. The radio task still needs the
flash cache.

## Station heap and throughput

With `-Os`, the four-buffer station freed **31,596 bytes of internal heap after
DHCP** compared with full CedarMAC. Stock still had 7,448 more bytes
free. The largest contiguous free block was 110,592 bytes in all
seven builds.

The [paired test](../tests/footprint/README.md) predates the change to
allocate the callback buffer on demand. It used the same two
M5StickCs with ESP-IDF v6.1.1. The stock WPA2 AP sent to a 160 MHz
station on channel 1 with HT20 and power saving off. All stations ran
the socket reader on CPU 1. The application includes
socket buffers and instrumentation, so its sizes differ from the
[station example](#compare-build-sizes).

| Compiler | Station | Free after DHCP | Minimum free through traffic | TCP Mbit/s | UDP missing / sent |
| --- | --- | ---: | ---: | ---: | ---: |
| `-Os` | Stock ESP-IDF | 219,416 | 190,028 | 19.39 | 0 / 24,997 |
| `-Os` | Full CedarMAC | 180,372 | 152,960 | 17.28 | 0 / 25,000 |
| `-Os` | CedarMAC station, 4 buffers | 211,968 | 185,796 | 20.02 | 0 / 25,000 |
| `-O2` | Stock ESP-IDF | 219,292 | 189,868 | 17.89 | 0 / 24,986 |
| `-O2` | Full CedarMAC | 180,236 | 153,996 | 19.04 | 0 / 25,000 |
| `-O2` | CedarMAC station, 10 buffers | 192,996 | 165,620 | 19.57 | 0 / 25,000 |
| `-O2` | CedarMAC station, 4 buffers | 211,816 | 184,448 | 19.70 | 0 / 24,988 |

Heap in bytes and TCP goodput are medians of five runs. The minimum
includes startup, association and traffic. Each run required a reconnect
and a second TCP exchange. At `-Os`, TCP ranged from 17.63 to 20.00 Mbit/s for
stock and from 18.67 to 20.62 for the four-buffer station. Those ranges
overlap. Other APs and workloads can change the results.

At `-O2`, reducing the ring from ten to four freed 18,820 bytes after
DHCP. TCP ranges overlapped here too. Median UDP offered load was
15.99–16.00 Mbit/s. Each denominator counts successful socket sends
out of 25,000 attempts. All stations received every accepted datagram
at the 8 Mbit/s target too.

### Where to run the receiver

On a dual-core original ESP32 the CedarMAC radio worker runs at
priority 22 on CPU 0. The [ESP-IDF v6.1.1 defaults](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/performance/speed.html)
place both the stock Wi-Fi task (priority 23) and `app_main` (priority 1)
on CPU 0. The TCP/IP task can run on either CPU. Moving `app_main`
only moves work done there. The [ICMP burst comparison](sleep.md#core-affinity)
also moves lwIP because it generates the replies.

At `-Os`, moving the four-buffer station's socket reader from
CPU 0 to CPU 1 raised median TCP goodput from **10.44 to 20.02 Mbit/s**
without increasing flash, static DRAM or IRAM. At the higher UDP rate,
309 of 25,000 datagrams were missing on CPU 0 and none on CPU 1.
In separate diagnostic runs every missing packet matched a failed
post to the 32-entry lwIP socket queue. The packets had reached the
network interface. A larger DMA ring did not eliminate that loss.

The test reads sockets in `app_main`, so its `-core1` profiles set
`CONFIG_ESP_MAIN_TASK_AFFINITY_CPU1=y`. If your application reads
from a dedicated task, try pinning just that task to CPU 1. When CPU 1
is busy, try `CONFIG_CEDARMAC_RX_IRAM_OPT=y` instead. With the reader
on CPU 0, this reached 14.22 Mbit/s with no loss among 24,987 accepted
high-rate datagrams. Test under your normal CPU load before shrinking
the [receive ring](#receive-buffers).

## Bluetooth LE

On the original ESP32, Wi-Fi and Bluetooth share the radio. CedarMAC
uses the ESP-IDF PHY and hardware arbitration by default. The
[optional Classic scheduler](#optional-classic-scheduler) is separate
from this BLE test.
With a single active NimBLE connection, stopping Wi-Fi previously
stalled GATT traffic and led to a supervision timeout. From `ba6f6a3`,
the driver releases its Wi-Fi clock reference without leaving the
MAC in reset. The PHY and power domain retain their own reference
counts. Bluetooth is optional and the default builds leave it out.

### Two-board BLE test

Use the [paired Wi-Fi projects](api.md#two-board-wi-fi-test), fresh
build directories and fresh sdkconfig paths. Add
`-D CEDARMAC_PAIR_BLE=ON` to both build commands. Append the following
files to the respective `SDKCONFIG_DEFAULTS` lists with absolute paths.

- On the CedarMAC station use `sdkconfig.dfs.defaults` and
  `tests/sdkconfig.ble.defaults`.
- On the stock AP use `tests/espnow_peer/sdkconfig.burst.defaults`
  and `tests/sdkconfig.ble.defaults`.

The [BLE configuration](../tests/sdkconfig.ble.defaults) selects
size optimization, places the controller and NimBLE host on CPU 1
and disables bond persistence. After flashing both boards, run

```sh
for test in ble ble-first ble-burst
do
    python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --case "$test" || break
done
```

The [link test](../tests/ble_link.c) uses a fresh pair of random
static addresses, directed advertising and identical GAP service
tables. The central reads and verifies the peer's device name about
ten times per second. In the first two cases the station is the
central. The tests start Wi-Fi first or BLE first, exchange pings,
stop and restart Wi-Fi, then reverse the shutdown order. Reads must
keep advancing for four seconds after **each** Wi-Fi shutdown.
In `ble-burst` the station is the BLE peripheral during the
[HT20 test](sleep.md#paired-ht20-burst-test).

Two M5StickC Plus2 boards with ESP-IDF v6.1.1 and station AP relay
support compiled in completed three repetitions of each case. Each
Wi-Fi-first run recorded 323 successful reads, the BLE-first runs
recorded 343, 346 and 339. The burst tests returned 1,440 of 1,440
echoes with 34–37 reads during each 120-request trial. The link
remained connected without a failed GATT read.

After the [Classic shutdown change](#wi-fi-shutdown-and-simultaneous-traffic),
a repeat at `5cb26cf` completed 350 reads with BLE first and 316 with
Wi-Fi first. All 480 Wi-Fi replies arrived during the burst test,
with 35–36 reads per trial. This build used hardware arbitration.

This covers one BLE connection at a modest request rate. It does
not establish audio performance, sustained throughput, scan latency
or support for Classic Bluetooth.

## Classic Bluetooth

On the original ESP32, use the [optional scheduler](#optional-classic-scheduler)
for experiments with one BR/EDR link and a Wi-Fi station. The
[hardware results](#classic-interoperability-results) include a Linux
Bluetooth client and separate Wi-Fi AP. Sustained Wi-Fi traffic can
still lose replies. With [Classic on both ESP32 boards](#classic-on-both-esp32-boards)
even Wi-Fi association can fail. The tests cover direct L2CAP echo,
with no audio or serial port profile.

The [Classic test](../tests/classic_link.c) opens a direct Bluedroid
L2CAP channel between the two test boards. The client sends a 32-byte
numbered test message about ten times per second. Both ends check
the entire message. They use temporary addresses, stay undiscoverable
and accept one peer. The fixture requests no L2CAP security. Use it
only on a test bench with dummy data. Neither image initializes NVS.
Bluedroid can report that it could not load a saved configuration.

Both Classic test images limit the host and controller to one ACL
connection and omit SDP record management. The client already knows
the L2CAP service number. In BR/EDR-only mode the fixture also
[releases the unused BLE controller memory](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/bluetooth/controller_vhci.html#_CPPv429esp_bt_controller_mem_release13esp_bt_mode_t)
before controller initialization. BLE then stays unavailable until
reset. CedarMAC leaves that decision to the application.

Follow the [paired Wi-Fi build](api.md#two-board-wi-fi-test) with fresh
build directories and sdkconfig files. Set `-D CEDARMAC_PAIR_CLASSIC=ON`
in both projects. Use absolute paths in `SDKCONFIG_DEFAULTS`.

- Append `sdkconfig.dfs.defaults` and `tests/sdkconfig.classic.defaults`
  to the station defaults.
- For the reference board use `tests/espnow_peer/sdkconfig.defaults`,
  `tests/sdkconfig.classic.defaults`,
  `tests/espnow_peer/sdkconfig.classic.defaults` and
  `tests/espnow_peer/sdkconfig.burst.defaults`, in that order.
  The reference build omits unused Wi-Fi protocols to fit Bluedroid
  and the WPA2 tests in the 1 MiB app partition.

First flash the reference image on **both** boards for a control.
Then flash the CedarMAC station on the first port. Each case resets
both boards and generates a fresh test network.

```sh
# Two stock ESP-IDF images
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --case classic-idf
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --case classic-first-idf

# CedarMAC station and stock AP
for test in classic classic-first classic-idle classic-burst classic-stop
do
    python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --case "$test"
done
```

The first two tests use the same Wi-Fi cycles, ping counts and
post-shutdown checks as BLE. The station starts the L2CAP connection.
The burst test reverses the Bluetooth roles and checks 480 Wi-Fi echo
requests by default while the station changes sleep policy.

To keep the Bluetooth roles fixed across tests, pass `--classic-client ap`
or `--classic-client station` to each two-board Classic case. The chosen
board opens the link, sends numbered requests and counts verified
echoes. Wi-Fi roles and startup order stay unchanged. For example,
`--case classic-first --classic-client ap` makes the AP board connect
to the station over Bluetooth before either starts Wi-Fi. Omit this
option when using the [Linux client](#linux-classic-client).

On two M5StickC Plus2 boards with ESP-IDF v6.1.1 and the harness in
`b1d8a09`, two stock images completed both Wi-Fi cycles and 326 L2CAP
echoes starting Bluetooth first. Starting Wi-Fi first, the second
join failed once with reason 4. The repeat completed both cycles and
241 echoes. Each complete run returned all 30 pings.

**Hardware arbitration.** With the CedarMAC station and AP relay compiled in,
starting Classic first led to failed Wi-Fi authentication or association
(reason 205). With Wi-Fi first, replies dropped as soon as the Classic
link became active. With DFS disabled the station received 3 of 5 ping replies.
Reversing the Bluetooth roles returned 26, 19, 20 and 19 out of 120
Wi-Fi echoes per burst, with 28–29 successful L2CAP echoes in each
trial. In the first trial the station delivered 119 frames to the
network interface without a queue or interface drop. The Wi-Fi
transmitter reported missed acknowledgements. These results rule out
relying on the BLE result for Classic Bluetooth.

### Linux Classic client

Use `--classic-ssh user@host` to move the L2CAP client to a Linux
computer. The AP then runs Wi-Fi alone. The station uses a temporary
address and accepts only the Linux controller's address. The
[client](../tests/classic_linux.py) checks the sequence and all 32
bytes of every echo. It runs from memory over SSH. After verifying
the first echo, it knows which test link to release on exit. It
closes the socket, calls `bluetoothctl disconnect` for that temporary
address only and checks `bluetoothctl devices Connected` before
the boards reset. It does not change adapter settings or pair devices.
The first connection can fail with `EHOSTDOWN` even on the stock
station. The client reports that error and retries once with a new
socket within the original 13-second budget. After the link opens,
a disconnect, stall or incorrect echo fails the test.

The host needs noninteractive SSH access, Python 3 with Bluetooth
socket support, permission to disconnect the test link through
`bluetoothctl` and one powered BR/EDR controller. Use
the same two images and ports as above. Run the `-idf` cases first
with the stock image on both boards, then switch the station to
CedarMAC and drop the suffix.

```sh
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 \
    --case classic-idle-idf --classic-ssh user@host
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 \
    --case classic-stop-idf --classic-ssh user@host
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 \
    --case classic-burst-idf --classic-ssh user@host
```

`classic-idle` starts Bluetooth first, joins the AP with sleep off and
leaves Wi-Fi quiet for eight seconds. It checks L2CAP progress every
second, then checks the original association and DHCP lease before and
after five pings. Continuous pings can conceal missed beacons by
resetting the station's six-second inactivity timer.

`classic-stop` checks progress for four seconds before disconnecting
and four seconds after stopping the station. It isolates shutdown
from the simultaneous ping checks in `classic` and `classic-first`.
`classic-burst` records Wi-Fi delivery and L2CAP progress independently.
Rebuild both images and use the same `--listen-interval` (8 or 10
beacons, default 10) for `classic-burst-idf` and `classic-burst`.
Earlier stock control runs used eight beacons and CedarMAC used ten.
The stock control checks the same replies and association.
Set [`--count 1200`](sleep.md#paired-ht20-burst-test) for a longer
run of four 1,200-request trials on either AP.
CedarMAC also checks the negotiated RX window, Block ACK, buffer
drops and modem naps. The [Linux AP variant](sleep.md#linux-ap-burst-test)
uses one ESP32 and two Linux hosts to change the AP while keeping the
same Classic client.

#### Wi-Fi shutdown and simultaneous traffic

On two M5StickC Plus2 boards with ESP-IDF v6.1.1 and a Linux
BR/EDR client, the stock station passed both startup orders, all
30 pings in each order and the separate 480-reply burst. The stock
AP had no Bluetooth link of its own.

With CedarMAC, L2CAP continued after disassociation but stalled at
Wi-Fi shutdown in all three runs that reached that step. Restoring
Bluetooth priority after the final Wi-Fi MAC reset kept the link
moving in all seven runs that reached shutdown. Two more attempts
could not open the link and one stopped early while waiting for the
AP to report departure. The isolated shutdown test now leaves that
last check to the full cycle test. A two-board Classic link also
passed the isolated check.

With hardware arbitration, simultaneous traffic still fails. The CedarMAC station returned
480/480 replies without Bluetooth. With Classic active, it returned
79/480 before the shutdown change and 96/480 after it. In the first
120-request burst before the change, the station delivered 120
packets to ESP-NETIF, recorded 617 TX retries and 101 failed
transmissions, and the AP received 24 replies. The station recorded
no interface or TX queue drops in that interval. With Classic first,
the station could still fail to join with reason 201.

### Optional Classic scheduler

For an ESP32 station with the built-in Bluedroid BR/EDR-only controller,
enable `CONFIG_CEDARMAC_BT_COEX=y` under **CedarMAC Wi-Fi**. To reproduce
the test, append [this defaults file](../tests/sdkconfig.coex.defaults)
after `tests/sdkconfig.classic.defaults` on the CedarMAC station. Keep
the reference build unchanged. Run `classic-first`, `classic`, `classic-idle`,
`classic-burst` and `classic-stop` with the Linux client above.

This experimental option links ESP-IDF's proprietary `libcoexist.a`
for [radio arbitration](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/coexist.html).
The stock Wi-Fi MAC, ESP-NOW and supplicant archives remain excluded.
The option is off by default. The Wi-Fi request IDs are private to the
ESP32 scheduler in ESP-IDF v6.1.1. Retest after SDK changes.

The Wi-Fi worker requests 20 ms for probe and join exchanges and
12 ms for connected transmissions. Each request can cover the peer's
immediate reply. On association the worker requests one beacon period
(up to 150 ms). Until it hears a verified beacon it shifts the receive
window by 8.5 ms per period to find the AP's timing.

With Classic active and an AP beacon interval of at least 50 ms, the
worker requests reception 6 ms before each expected beacon while the
PHY is on. A missed beacon leaves the next deadline in place. This
uses the existing wake timer, preserves earlier ESP-NOW deadlines and
skips periods spent in modem sleep. Waking the modem makes a separate
25 ms request. Wi-Fi shutdown releases the outstanding requests and
its scheduler reference. Bluetooth keeps its own reference.

#### Classic interoperability results

Two M5StickC Plus2 boards ran ESP-IDF v6.1.1 on channel 6. One was a
Wi-Fi-only AP. The other ran the station and one BR/EDR link to a
Linux laptop. Every boot used the same four 120-request trials, with
sleep off, maximum, maximum and off. The laptop checked each numbered
L2CAP echo. The full CedarMAC build included the station recorder.

| Station | Listen interval | Boots | Sleep off | Maximum sleep | Peak unanswered at maximum sleep | L2CAP echoes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP-IDF | 10 | 1 | 240/240 | 240/240 | 6–12 | 206 |
| ESP-IDF | 8 | 1 | 240/240 | 240/240 | 6–11 | 206 |
| CedarMAC before `d8d06fe` | 10 | 3 | 720/720 | 719/720 | 60–66 | 637 |
| CedarMAC before `d8d06fe` | 8 | 3 | 720/720 | 720/720 | 48–54 | 638 |
| CedarMAC at `d8d06fe` | 10 | 3 | 720/720 | 720/720 | 60–66 | 646 |
| CedarMAC at `d8d06fe` | 8 | 3 | 720/720 | 720/720 | 50–54 | 641 |

Allocating the [callback buffer](monitor.md#application-interface)
on demand freed 4,112 bytes of static RAM in this application. The
one missing request in the earlier build coincided with `rx_nomem 1`.
The next six boots returned all 2,880 replies with no allocation
failures. The [longer Linux AP comparison](sleep.md#classic-bluetooth-burst-comparison)
still encountered memory pressure with sleep off.

With Bluetooth off, the stock station had 54–60 requests outstanding
at ten beacons and 48 at eight. With Bluetooth on, its peak fell to
12. The stock tests read back the requested policy and channel. The
time that the modem actually spent asleep is unknown. CedarMAC
recorded naps and buffered delivery in every maximum-sleep trial.

The same CedarMAC station returned all 60 pings across four Wi-Fi
cycles. The Linux client verified 320 L2CAP echoes with Classic
started first and 301 with Wi-Fi started first. In separate checks it
verified 130 echoes through the idle test and 68 through the shutdown
test. None of the twelve CedarMAC links across these checks, the six
paired bursts and the two long Linux AP runs needed a page retry.

In [longer tests on channels 1, 6 and 11](sleep.md#matched-channel-tests)
the laptop verified 2,364 echoes with the ESP32 AP and 2,131 with
the Linux AP. The Classic link kept moving even when Wi-Fi lost
replies. Check each transport independently.

With a [wired sender and OpenWrt AP](openwrt.md#matched-runs), the
laptop verified 1,570 CedarMAC L2CAP echoes across two runs at eight
and ten beacons. Wi-Fi returned 9,551/9,600 replies with Classic active.
Stock Wi-Fi returned 9,598/9,600 with 1,539 L2CAP echoes. All four
Classic links continued through Wi-Fi shutdown.

With the [station-only build](../tests/sdkconfig.pair-sta.defaults)
and the same Linux client, one Bluetooth-first test stalled after
13 echoes. Two repeats passed with 314 and 315 verified echoes.
Wi-Fi first passed with 295, the idle test with 131 and shutdown
with 67. At eight beacons the station returned 480/480 Wi-Fi replies.
At ten it returned 474/480, skipped six receive positions in one
maximum-sleep trial and received no aggregates in the last two trials.

#### Classic on both ESP32 boards

Here the ESP-IDF AP was also the station's Bluetooth peer. Both
M5StickC Plus2 boards ran ESP-IDF v6.1.1. The station ran stock Wi-Fi
or full CedarMAC at `5cb26cf` with the Classic scheduler and no recorder.
Use the [two-board tests](#classic-bluetooth) at `26ec59c` with
`--classic-client ap` or `--classic-client station`. The Wi-Fi roles
stay fixed. Each run starts from a reset.

On channel 6, when the AP initiated L2CAP, stock completed both
Wi-Fi cycles starting Bluetooth first (285 echoes) and Wi-Fi first
(241 echoes). It also passed the idle test (106 echoes). With the
station initiating, stock failed a Wi-Fi join in all six attempts
across the same three cases, sometimes on the second cycle.

CedarMAC failed all three cases with the AP initiating. The
Bluetooth-first test stalled after ten echoes. Starting Wi-Fi first
returned four of five pings and the idle test failed to join.
With the station initiating, both attempts at each case failed
during association or pings. The separate station shutdown test
passed on both drivers, with 49 echoes on CedarMAC and 53 on stock.

At ten beacons with the AP initiating on channel 6, CedarMAC returned
337/480 Wi-Fi replies and 321/480 on repeat. It recorded 928 and
926 retries respectively and closed its TX Block ACK agreement both
times. Stock returned 480/480. With the station initiating, both
drivers' tests ended early when the AP could not submit a complete
burst on time.

At eight beacons the stock control returned 480/480 with the AP
initiating and 113/480 with the station initiating. In the latter
run L2CAP verified 23 echoes per trial even as Wi-Fi returned 84,
29, 0 and 0 replies. The CedarMAC runs ended early. The AP hit its
submission limit in both directions and a repeat lost Classic traffic.

**Channel comparison.** A separate series used `--listen-interval 8`,
`--count 120` and both L2CAP initiators on each channel. Each cell
shows replies out of 480 on one association. Incomplete means the
reference AP could not submit all 120 requests within the pacing
limit in at least one trial. Unsent requests do not count as losses.

| Channel | CedarMAC, AP initiates | CedarMAC, station initiates | Stock, AP initiates | Stock, station initiates |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 399 | Incomplete | 480 | Incomplete |
| 6 | Incomplete | Incomplete | 480 | Incomplete |
| 11 | 424 | Incomplete | 480 | Incomplete |

On channels 1 and 11 with the AP initiating, CedarMAC closed its TX
Block ACK agreement and recorded 85 and 58 failed transmissions
respectively. Neither run had a receive allocation failure. Stock
returned every reply with the AP initiating, but also hit the AP
submission limit on all three channels with the station initiating.
Keep the Bluetooth initiator fixed when comparing drivers. These
results do not establish which radio missed an acknowledgement.

#### Initial scheduler results

On two M5StickC Plus2 boards with a Wi-Fi-only ESP-IDF AP and a Linux
Classic client, the first scheduler revision (`8c8c7a7`) passed two runs in each startup order
(120/120 pings across eight Wi-Fi cycles). Three bursts with established
links returned 1,440/1,440 replies. The laptop verified 227, 227 and 228
L2CAP echoes during those runs. All six maximum-sleep trials recorded
both naps and buffered delivery. The recorder counted 295 TX retries
and zero failed transmissions across the twelve trials.

One more burst attempt failed to open the Classic link, including its
retry. The isolated shutdown test passed after one initial page retry.
Both preceded the Linux teardown change below. Enabling the scheduler
grew the test image with the recorder from 920,320 bytes to 933,616 bytes.

Two later bursts on the same firmware returned 469/480 and 479/480.
The recorder showed 11 skipped RX positions in the first run and one
failed transmission in the second. A repeat of `classic-first` also
missed a ping, and another failed to find the AP (reason 201).
In an instrumented run both ping cycles passed even though the station
heard only one beacon per cycle. With Wi-Fi idle it missed the AP's
beacons for six seconds and disconnected (reason 200). The stock
station passed `classic-idle-idf` with 132 Linux echoes.

#### Scheduled beacon reception

With the receive deadlines above, the station passed `classic-idle`
and both `classic-first` cycles with 130 and 322 verified Linux echoes
respectively. With a Wi-Fi-only AP logging reply times, it returned
480/480 replies with Classic (218 L2CAP echoes) and 480/480 with
Bluetooth off. The scheduler increased the image with the recorder
from 920,320 to 934,080 bytes.

These initial measurements used one numbered L2CAP echo stream and an
HT20 station on channel 6. Audio, multiple links, dual-mode Bluetooth,
CedarMAC SoftAP and simultaneous ESP-NOW traffic remain untested.

#### Repeated Linux connections

Closing just the L2CAP socket and resetting the station left old
Bluetooth ACL links on the laptop for about 20 seconds. Several
test addresses could still appear connected at once. In a short
setup test, each boot joined the Wi-Fi AP, opened a fresh Classic
link from Linux, checked progress for 650 ms and closed the client.

| Linux client cleanup before reset | First attempt | Connected after at most one retry |
| --- | ---: | ---: |
| Close the socket | 5/10 | 6/10 |
| Close and wait four seconds | 10/10 | 10/10 |
| Close and explicitly disconnect the test link | 10/10 | 10/10 |

The last series took 2.18–2.29 seconds per connection from starting
the SSH client to confirming the first echo. All three used the same
station firmware and the standard Bluetooth page scan settings.

#### Classic traffic and receive memory

With a Wi-Fi-only ESP-IDF AP and the Linux L2CAP client, matching the
station listen intervals exposed a difference in the number of unanswered
requests. These runs used the scheduled beacon windows and the original
Classic test memory settings. Each boot sent 240 requests with sleep off
and 240 with maximum modem sleep.

| Station | Beacons | Boots | Sleep off | Maximum sleep | Peak unanswered at maximum sleep | L2CAP echoes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP-IDF | 10 | 2 | 480/480 | 480/480 | 6–12 | 411 |
| ESP-IDF | 8 | 2 | 480/480 | 480/480 | 6 | 410 |
| CedarMAC | 10 | 3 | 720/720 | 715/720 | 60–66 | 638 |
| CedarMAC | 8 | 3 | 720/720 | 720/720 | 48–54 | 645 |

Two instrumented ten-beacon runs each missed request 65. In each run
one 1,513-byte Ethernet allocation failed before ESP-NETIF could see
the packet. With the [station recorder](api.md#station-incident-recorder)
and the updated counters, a repeat missed requests 64 and 65. It
recorded `rx_nomem 2`, a full 16-entry TX queue and zero ESP-NETIF drops.

Releasing the unused BLE region raised free heap during the test from
about 70,460 to 75,220 bytes. Matching the host to the single controller
connection and omitting SDP record management brought it to about 77,520
bytes. On a [Linux AP](sleep.md#linux-ap-burst-test), the latter build
returned 960/960 replies with sleep off and 959/960 at ten beacons with
maximum sleep. The missing request coincided with another 1,513-byte
allocation failure. Leave room for buffered traffic when sizing a
Classic application. Compare both intervals and check `rx_nomem` under
the intended load.

## Use a prebuilt library

Extract `cedarmac-package.zip` and set `CEDAR` to the extracted directory.
Use the same `EXTRA_COMPONENT_DIRS` command above or install from that
directory with the script below. Keep the headers, CMake files and
`components/cedarmac/libcedarmac.a` together. This build needs ESP-IDF
but skips the hostap download and driver compilation.

To create the ZIP, run this **in the source checkout** with ESP-IDF active.

```sh
idf.py -B build-cedarmac -D SDKCONFIG="$PWD/sdkconfig.library" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" cedarmac_package
```

Share only `build-cedarmac/cedarmac-package.zip`. It contains the driver,
headers, build support, CedarMAC’s MIT license, the ESP-IDF license and
third-party notices. The application, profiles and SDK libraries stay out
of the package.

Use the [same target and compatible configuration](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/build-system.html#using-prebuilt-libraries-with-components).
The package checks the SDK and compiler versions, driver features and selected
FreeRTOS, PHY, lwIP and crypto settings. Match
`CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES` in the archive and application
because it controls the [Wi-Fi static neighbor API](api.md#low-level-wi-fi-drivers).
You can use one package across
[IPv4 forwarding and NAT settings](softap.md#ipv4-routing-and-nat). If the
package reports a configuration mismatch, build your application from source
and run `idf.py -B build-cedar cedarmac_package` in that same build directory.

## Install in a dedicated SDK checkout

Use this option to run plain `idf.py build` for **all original ESP32 projects**
using one ESP-IDF v6.1.1 checkout. Activate that checkout first. Keep the
CedarMAC source or extracted package directory in place while installed.

```sh
python3 "$CEDAR/tools/patch_idf.py" install
python3 "$CEDAR/tools/patch_idf.py" status
idf.py -B build-cedar-sdk build
```

This example uses the application's normal `sdkconfig` in a separate build
directory. To keep driver-specific changes separate, prepare `sdkconfig.cedar`
as above and pass `-D SDKCONFIG="$PWD/sdkconfig.cedar"` on the first build.

The installer adds an ESP32-only component override in
`tools/cmake/project.cmake`. It renames the SDK's
`components/esp_wifi/lib/esp32` directory to `esp32.cedarmac-disabled`
so the old MAC archives are unavailable at their normal paths. It leaves the
headers, PHY, RTC and other chip targets in place. Builds that replace
`COMPONENT_DIRS` or define another project-local `esp_wifi` are rejected.
Pass `--idf /path/to/esp-idf` to select a checkout explicitly.

Before updating ESP-IDF, its submodules or the CedarMAC path, restore stock Wi-Fi.

```sh
python3 "$CEDAR/tools/patch_idf.py" remove
python3 "$CEDAR/tools/patch_idf.py" status
```

Removal preserves edits outside the managed block. If both archive directories
exist, the script stops to protect both copies. Use a fresh build directory
for the stock driver.

## Application requirements

- Include `esp_wifi.h` and initialize with `WIFI_INIT_CONFIG_DEFAULT()`.
  Profiles stay in RAM by default. To [persist them in flash](api.md#flash-storage),
  enable `CONFIG_CEDARMAC_NVS=y`, add `nvs_flash` to the application’s
  requirements and call `nvs_flash_init()` before `esp_wifi_init()`.
  The driver ignores this repository's local profile headers.
- Keep IPv4, the lwIP DHCP server and the ESP32 PHY enabled. APSTA honors
  [lwIP IPv4 forwarding and NAT settings](softap.md#ipv4-routing-and-nat).
  Leave IPv6 forwarding off. See [API behavior and limits](api.md#behavior-and-limits).
- This replaces the Wi-Fi component at the public API boundary. Recompile
  the application and any code that uses the initializer. Espressif's
  private `libnet80211.a` and `libpp.a` interfaces are unsupported.
  The radio still needs `libphy.a` and `librtc.a`.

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

## Station-only build

For a product that only joins a network, enable **Component config →
CedarMAC Wi-Fi → Build only the ESP-IDF Wi-Fi station** or add
`CONFIG_CEDARMAC_STA_ONLY=y` to the project's `sdkconfig.defaults` before
the first build. Keep using `WIFI_INIT_CONFIG_DEFAULT()` and `WIFI_MODE_STA`.
The normal build still includes all roles.

The station keeps WPA, WPA2, WPA3, scanning, roaming, HT and power saving.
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

Use [ESP-IDF’s station example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/getting_started/station)
to compare the stock and CedarMAC builds with the same application settings.
Activate an unpatched ESP-IDF v6.1.1 checkout. Run the following in a
fresh directory next to the `cedarmac` checkout. The example uses placeholder
network settings. Neither build needs to be flashed.

```sh
git -C "$IDF_PATH" archive HEAD:examples/wifi/getting_started/station | tar -x
printf '%s\n' CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y CONFIG_ESPTOOLPY_FLASHMODE_DIO=y > sdkconfig
idf.py build
cp sdkconfig sdkconfig.cedar
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" \
    -D EXTRA_COMPONENT_DIRS=../cedarmac/components build
wc -c build/wifi_station.bin build-cedar/wifi_station.bin
idf.py size
idf.py -B build-cedar size
```

Use the `.bin` lengths for flash usage. The size tool’s image estimate
can differ slightly because of padding. For exact RAM totals, run
`python -m esp_idf_size --format json2` on each `wifi_station.map` file
and read the `used` values for DRAM and IRAM.

Static DRAM includes buffers that CedarMAC reserves at build time. Also
check free heap after Wi-Fi starts in your own application. The drivers
allocate different amounts of memory at runtime.

### Instruction RAM

Run `idf.py -B build-cedar menuconfig` and open **Component config →
CedarMAC Wi-Fi**. Both switches default to on with **Optimize for
performance** (`-O2`) and off otherwise. They work independently with
source builds and prebuilt libraries.

| Switch | Functions moved from flash | Extra IRAM |
| --- | --- | ---: |
| **Run station receive functions from IRAM**<br>`CONFIG_CEDARMAC_RX_IRAM_OPT` | Reception, reordering and decryption | 9.4 KiB |
| **Run station transmit functions from IRAM**<br>`CONFIG_CEDARMAC_TX_IRAM_OPT` | Transmission, aggregation and encryption | 4.9 KiB |

These are rounded costs for the ESP-IDF v6.1.1 station example at `-O2`.
Both together used 14.2 KiB. Turn both off to keep these functions in
flash, or disable one if your application needs more IRAM. Rebuild and
check your link map for the exact cost. The radio task still needs the
flash cache.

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
FreeRTOS, PHY, lwIP and crypto settings. For different settings, build your
application from source and run `idf.py -B build-cedar cedarmac_package`
in that same build directory.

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
  Use `WIFI_STORAGE_RAM` and supply the network profile at runtime.
  The driver ignores this repository's local profile headers.
- Keep IPv4, the lwIP DHCP server and the ESP32 PHY enabled. Disable IP
  forwarding. See [API behavior and limits](api.md#behavior-and-limits).
- This replaces the Wi-Fi component at the public API boundary. Recompile
  the application and any code that uses the initializer. Espressif's
  private `libnet80211.a` and `libpp.a` interfaces are unsupported.
  The radio still needs `libphy.a` and `librtc.a`.

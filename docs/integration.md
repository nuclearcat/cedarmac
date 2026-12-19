# Use CedarMAC in an ESP-IDF application

For the original ESP32 with ESP-IDF v6.1.1, point your project at this
checkout's `components` directory. Keep your own `app_main`. In your
application component, declare `PRIV_REQUIRES esp_wifi` or add `esp_wifi`
to the existing requirements.

## Build from source

Activate ESP-IDF, then run this in the application directory. Set
`CEDAR` to the absolute path of your CedarMAC checkout.

```sh
CEDAR="$HOME/Documents/ESP32/cedarmac"
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" \
    -D EXTRA_COMPONENT_DIRS="$CEDAR/components" build
```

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
headers, build support and notices. The application, profiles and SDK
libraries stay out of the package.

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
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" build
```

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

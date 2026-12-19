# Use CedarMAC in an ESP-IDF application

For the original ESP32 with ESP-IDF v6.1.1, point your project at this
checkout's `components` directory. Keep your own `app_main`. In your
application component, declare `PRIV_REQUIRES esp_wifi` or add `esp_wifi`
to the existing requirements.

## Build from source

Activate ESP-IDF, then run this in the application directory. Set
`CEDAR` to the absolute path of your CedarMAC checkout.

```sh
CEDAR="$HOME/Documents/ESP32/esp32-wifi-test"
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

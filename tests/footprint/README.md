# Paired station memory and throughput test

Use two original ESP32 boards, an unpatched ESP-IDF v6.1.1 checkout and
two trusted USB cables. The laptop stays on its current network. The
stock AP has no internet uplink. Both images keep the test network
in RAM. The runner creates a fresh name and password for each trial.

## Run

Activate ESP-IDF and run from the CedarMAC root. Check the ports first.
These commands replace the firmware on both boards. To build without
flashing, omit `-p PORT flash`.

```sh
bash tests/footprint/build.sh ap -p /dev/ttyUSB1 flash
bash tests/footprint/build.sh stock -p /dev/ttyUSB0 flash
python tests/footprint/run.py --station /dev/ttyUSB0 --ap /dev/ttyUSB1 --runs 3
```

For an **original M5StickC with AXP192 and MPU6886 and no accessories**,
put `--m5stickc` **before the profile name** on that board's build command
to switch off the display and other peripherals. Other boards can use
these pins for flash. For example, use
`bash tests/footprint/build.sh --m5stickc ap -p /dev/ttyUSB1 flash`.

Keep the AP and board positions fixed. Flash each station profile on the
same board and run the Python command again. Repeat in reverse order to
check for changes in channel conditions. Use `--json` for one numeric
record per complete trial. A failure stops the test. The runner resets
the two boards at exit.

| Profile | Wi-Fi driver and compiler settings |
| --- | --- |
| `ap` | Fixed stock ESP-IDF WPA2 access point |
| `stock` | Stock ESP-IDF station, SoftAP disabled |
| `full` | Default CedarMAC Wi-Fi API |
| `sta10`, `sta6`, `sta4` | Station-only CedarMAC with the specified receive count, 4–10 |
| `sta4-flash` | Four buffers and both CedarMAC RX/TX IRAM placement options off |
| `stock-os`, `full-os`, `sta4-os` | Same station profiles optimized for size |
| `stock-core1`, `full-core1`, `sta10-core1`, `sta4-core1` | Performance builds with the socket reader on CPU 1 |
| `stock-os-core1`, `full-os-core1`, `sta4-os-core1` | Size builds with the socket reader on CPU 1 |
| `sta4-noft-os-core1` | Four-buffer size build on CPU 1 with 802.11r omitted |
| `sta4-nosae-os-core1` | Same four-buffer build with SAE omitted and 802.11r included |
| `sta4-compact-os-core1` | Same four-buffer build with both SAE and 802.11r omitted |
| `full-os-rx`, `sta4-os-rx` | Size builds with just the CedarMAC RX functions in IRAM |

The [build script](build.sh) keeps separate configurations under
`build-footprint/` or `build-footprint-m5stickc/`. For a different permitted
channel, run the same build command with `menuconfig`, choose **Station
footprint test** and set the same channel on the AP and every station.
Then rebuild and flash. The runner checks both images before sending
any temporary network settings.

## What the numbers mean

- The same [station application](main/footprint.c) runs on every driver
  at 160 MHz, HT20, no power saving and `-O2` unless marked `-os`.
  The station's main task reads the sockets on CPU 0 unless marked
  `-core1`. That setting leaves Wi-Fi and lwIP task placement unchanged.
  It checks WPA2, the channel, negotiated PHY mode, DHCP and power policy.
  The [reference AP](sdkconfig.ap.defaults) uses 240 MHz, a sender on
  core 1, an eight-frame TX Block ACK window and 11b rates disabled.
  The default channel is 1. Both ends use the same [lwIP settings](sdkconfig.defaults).
- `before`, `started`, `joined`, `traffic` and `rejoined` report free,
  minimum free and largest contiguous block in **internal byte-addressable
  heap**. The first sample follows default netif creation. `joined` is
  500 ms after the IP event, before opening sockets. The minimum is
  cumulative since boot and includes startup and association. The sum
  of per-region minima can be lower than any instantaneous sample.
- The AP attempts 2,500 and 5,000 UDP datagrams of 1,200 bytes at 8 and
  16 Mbit/s, respectively. The station counts unique sequence numbers.
  Offered load uses only successful socket sends and the actual duration
  of the train, at least three seconds. Loss is missing unique packets
  divided by successful sends, summed across all runs at each rate.
  Sender rejections are separate. Compare
  loss only at comparable offered rates.
- The AP then writes TCP for four seconds. Goodput uses payload bytes
  received and time from the station's request to the last data read.
  The runner requires exactly matching TCP byte counts. The station must
  disconnect, obtain a new IP event, complete a second TCP exchange
  and shut down Wi-Fi before the run counts.

See the [paired results](../../docs/integration.md#station-heap-and-throughput)
and the [unchanged ESP-IDF station example](../../docs/integration.md#compare-build-sizes).
This test app adds socket buffers, measurement code and board support.

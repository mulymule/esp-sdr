# Radio Tools for the LILYGO T-Display-S3

Start the [non-touch LCD board](t-display-s3.md) with USB on the left. After
the waterfall appears, press **both buttons together**, then let go. Use
**GPIO0 / BOOT** to move down the menu and **GPIO14** to open a tool. Press
both together again to dismiss the menu. Capture pauses while the menu is open.
**Hold GPIO14 in the menu** to [flip the screen](t-display-s3.md#controls)
and remember the orientation. A short tap still opens a tool.

| Tool | Tap GPIO0 | Hold GPIO0 for 0.65 s | GPIO14 |
| --- | --- | --- | --- |
| Spectrum | Down 5 MHz | Cycle 80, 40, 16 MHz | Tap for up 5 MHz, hold to freeze or resume |
| BLE broadcasts | Cycle Auto, 37, 38, 39 | Cycle data, types, makers | Freeze or resume |
| Channel meter | Next channel | Zoom into the selected channel | Freeze or resume |
| Peak finder | Next peak | Zoom into the selected peak | Freeze or resume |
| Sub-GHz RX | Change band | Clear and retry | Freeze or resume |
| Sub-GHz sweep | Change band | Clear and retry | Freeze or resume |
| OOK timing | Change band | Clear and retry | Freeze or resume |
| RF burst | Change threshold | Arm or cancel rising trigger | Freeze or resume |
| Logic scope | Change timebase | Arm or cancel rising trigger | Freeze or resume |
| DC voltage | Clear history and extrema | Same as tap | Freeze or resume |
| Occupancy, Persistence, Signal Types | Next survey view | Clear the shared survey and resume | Freeze or resume |
| Quiet Channel | Next survey view | Zoom into the lowest channel if unique | Freeze or resume |

See [the receiver and probe guide](cc1101.md) for the seven CC1101 leads,
GPIO2 voltage limits, calibration, trigger behaviour and USB commands. The
menu spans three pages. Keep pressing GPIO0 to move between them. The
[room survey guide](room-survey.md) explains the four views on page 3,
automatic RF Burst gates and CSV export.

## Identify a broadcast

Open **BLE broadcasts** and leave it in **Auto** for a while. The receiver
listens on channels 37, 38 and 39 (2402, 2426 and 2480 MHz) in turn, spending
about 450 ms on each. The green number counts complete advertisements that
passed a 24-bit CRC. One transmitter may send many packets. The bars show
the share of accepted packets on each channel. Lock a channel with GPIO0
to spend more time listening there.

The middle row gives the latest recognised format or company label, channel,
advertising data length in bytes, PDU type and age. The three accepted types
are connectable undirected (ADV IND), non-connectable undirected (NONCONN)
and scannable undirected (SCAN IND). The lower panel keeps the most recent
supported sensor reading and its age. Values come from one advertisement.

Hold GPIO0 to see **BLE Types** with counts by format. Hold it again for
**BLE Makers** with the first seven different manufacturer codes plus an
overflow row. Some codes have short labels from the
[Bluetooth SIG assigned numbers](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Assigned_Numbers/out/en/index-en.html).
The code describes the advertised data format. It cannot establish a product
model, ownership or authenticity. Hold GPIO0 again to return to live data.

| Format | What the board can display |
| --- | --- |
| [BTHome v2](https://bthome.io/format/) | Public temperature, humidity, battery percentage and voltage. Encrypted frames show as locked. The parser stops at the first unknown object. |
| [Eddystone-TLM v0](https://github.com/google/eddystone/blob/master/eddystone-tlm/tlm-plain.md) | Temperature and supply voltage when present. Other Eddystone frames are counted by service UUID. |
| [Ruuvi RAWv2](https://docs.ruuvi.com/communication/bluetooth-advertisements/data-format-5-rawv2) | Temperature, humidity and battery voltage when present. |
| iBeacon | Format recognition from the manufacturer prefix and length. |
| Other advertising | Manufacturer data, 16-bit service data or a generic legacy advertisement. |

The board processes 16,380 packed I/Q samples at 16 MS/s per snapshot.
It tunes 4 MHz below the channel, shifts the reversed intermediate frequency
to baseband, filters and demodulates at four samples per symbol. It checks
the advertising access address, removes whitening and checks the CRC as
described in the [Bluetooth LE link layer](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core_v7.0/out/en/low-energy-controller/linklayer-ll--specification.html).
This samples legacy LE 1M broadcasts only. A packet must fit inside a single
snapshot of about 1 ms. Gaps, interference and channel changes can all cause
misses. A zero count does not establish that the channel is empty.

The decoder is receive-only and makes no scan requests or connections. It
discards advertiser addresses, names and beacon identifiers. Switching tools,
restarting the board or starting a normal PC receiver session clears the local
statistics. The ordinary ESP-SDR I/Q capture commands remain available.

## Find a frequency

**Channel meter** compares 13 overlapping 20 MHz windows centred on Wi-Fi
channels 1–13. The bars average the strongest log level in each 250 kHz
column, then smooth across display updates. Amber marks the highest mean.
Any signal in the window contributes, including non-Wi-Fi signals. Adjacent
channels overlap, and the analogue filter attenuates the band edges.

**Peak finder** ranks the four strongest 1024-point FFT bins across the
80 MHz span, excluding neighbours within 2 MHz of each selection. Several
peaks may come from one wide signal. Weak or empty bands can show noise
peaks. Levels are relative to digital full scale with automatic gain.

Tap GPIO14 to freeze the ranking, select a row with GPIO0, then hold GPIO0
to open the 16 MHz waterfall at the nearest 5 MHz tuning step.

## Inspect over USB

With the PC viewer disconnected and pyserial installed, run

```sh
python tools/tdisplay.py --port COM7 --mode BLE
python tools/tdisplay.py --port COM7 --radio --png broadcasts.png
python tools/tdisplay.py --port COM7 --mode MAKERS --png makers.png
python tools/tdisplay.py --port COM7 --mode SPECTRUM
```

The optional `LCDMODE` command accepts `SPECTRUM`, `MENU`, `BLE`, `TYPES`,
`MAKERS`, `CHANNELS`, `PEAKS`, `SUBGHZ`, `SWEEP`, `PULSES`, `BURST`, `LOGIC`,
`DC`, `OCCUPANCY`, `PERSIST`, `SIGNALS` and `QUIET`. Send `RELEASE` after a mode change to let
the idle loop run. Switching between the three BLE pages preserves counters.
`LCD?` reports the advertising channel frequency and 16 MS/s sample rate
in BLE mode. `RADIO?` returns the mode, current channel, packet total, three
per-channel counts, sensor reading count and the nine counts in BLE Types
display order. The helper sends `RELEASE` automatically.

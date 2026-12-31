# Survey a room with the T-Display-S3

The four survey views use the built-in receiver. Open **Radio Tools** by
pressing both buttons after startup. Tap **GPIO0** to reach **Occupancy**
on page 3, then **GPIO14** to open it. Leave the board still for 10–15 seconds.

- Tap **GPIO0** to cycle through all four views. They share the same samples.
- Tap **GPIO14** to freeze or resume the whole survey. You can change pages
  while frozen. Opening the menu also pauses sampling.
- Hold **GPIO0** on the first three views to reset and resume, useful after
  moving the board. On **Quiet Channel** it opens the 16 MHz waterfall at
  the lowest channel if there is a unique result.
- Leaving the survey for another tool, starting a PC receiver session or
  restarting the board clears the history. USB status reads pause capture
  until release.

## Reading the views

**Occupancy** covers 2402–2482 MHz. Each 250 kHz column shows the fraction
of sampled spectra in which it reached the gate. Gold marks the busiest
column and gives its centre and percentage. TOP is the full height of the
chart and adjusts to activity. GATE is the latest threshold in dBFS.

**Persistence** plots frequency horizontally and level vertically, from
0 dBFS at the top to −50 dBFS at the bottom. The stronger of each pair
of columns contributes to a 500 kHz by 1 dB cell. Blue marks rare visits,
yellow through white mark frequent visits. Cells fade by half every 256
snapshots. Levels below the plot still count toward occupancy.

**Signal Types** gives one shape estimate per snapshot. The firmware starts
at the strongest column and bridges gaps of up to three columns. A dense
12–24 MHz cluster near a Wi-Fi centre is Wi-Fi-like. A dense 0.75–2 MHz
cluster near a whole MHz is Bluetooth-like. Up to 0.5 MHz is narrow.
Other includes ambiguous or overlapping shapes. Below Gate means no column
reached the threshold. The percentages describe samples, not devices.
For packet evidence use [BLE Broadcasts](radio-tools.md#identify-a-broadcast)
separately. It checks the CRC of complete legacy advertisements.

**Quiet Channel** compares the average occupancy across each overlapping
20 MHz window centred on channels 1–13. Lower is quieter. The bars scale
to the highest score. Green marks the unique minimum after 128 samples.
Ties at 0.1 percentage point precision have no winner. Edge attenuation
can favour the outer channels. Compare the same board position over several
runs before using a result to inform Wi-Fi settings.

## What the percentages measure

Each snapshot uses a single 1024-point Hann FFT at 80 MS/s, covering
12.8 microseconds. Capture gaps can hide short signals. A column holds
the highest FFT bin in that slice of spectrum. The gate follows the 35th
percentile of the central 60 MHz of column levels plus 8 dB. Sampled
occupancy includes non-Wi-Fi energy, receiver spurs and possible interference
from the board or cable. It cannot measure network airtime or absolute power.

The FFT counter shows all snapshots since reset. At 16,384 effective
samples, the firmware halves the occupancy and class counts and their
denominator together, keeping recent activity influential. Persistence
has its own shorter decay. No raw samples or identifiers are logged.

## RF Burst in a busy room

Set the centre in Spectrum and open **RF Burst** on page 2. The default
**AUTO +20** gate sits 20 dB above the lower quartile of the 320 power
columns in each trace. Tap GPIO0 for **AUTO +14** to catch weaker bursts,
then for fixed −30, −20, −10 and −40 dBFS gates. The background estimate can
rise during sustained traffic. If the gate exceeds 0 dBFS it is above the
plot. The gate is independent of the FFT survey threshold.

Hold GPIO0 to arm or cancel. An automatic trigger requires 16 consecutive
columns at least 3 dB below the gate followed by four at or above it, about
51 and 13 microseconds respectively. This rejects single spikes and signals
already high when the trace began. A fixed gate accepts a single rising
crossing. A trigger freezes the matching trace on **HOLD**. Tap GPIO14 to
resume or hold GPIO0 to rearm. Short bursts can be missed.

## Read over USB

With pyserial installed and the PC viewer closed, run from the repository root.
Allow time between the first two commands for samples to accumulate.

```sh
python tools/tdisplay.py --port COM7 --mode OCCUPANCY
python tools/tdisplay.py --port COM7 --radio --csv room.csv --png occupancy.png
python tools/tdisplay.py --port COM7 --mode PERSIST --png persistence.png
python tools/tdisplay.py --port COM7 --mode SIGNALS
python tools/tdisplay.py --port COM7 --mode QUIET
python tools/tdisplay.py --port COM7 --burst-mhz 2452 --gate AUTO
```

- `SURVEY?` returns the mode, total FFT count, effective count N, latest
  floor and gate in dBFS, lowest channel (0 if undecided), five class
  counts and CH10 for channels 1–13 in tenths of a percent.
- `SURVEYBINS?` returns `BINS 320 <N> <crc32-hex>` followed by 320 little-endian
  unsigned 16-bit hit counts in ascending frequency order. The helper
  verifies the CRC and exports column bounds, counts and percentages.
- `BURSTCFG <MHz> <gate>` opens RF Burst using a 5 MHz tuning step from
  2402 through 2482 and `AUTO`, `AUTO14` or a fixed gate. Send `RELEASE`
  and wait for a live trace before `BURSTARM`. Release again to start
  sampling. `PROBE?` adds the estimated floor, automatic margin (0 for
  fixed), trigger decision and the simultaneous count at −20 dBFS.

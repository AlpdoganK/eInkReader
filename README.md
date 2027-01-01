# Pocket e-paper reader, ESP32-C6 SuperMini

Battery-friendly port of `../reader`. Books are added over Wi-Fi, because the
C6's USB port can't act as a USB drive.

## Wiring

| E-paper HAT | C6 SuperMini |
|-------------|--------------|
| VCC         | 3V3          |
| GND         | GND          |
| DIN         | GPIO7        |
| CLK         | GPIO6        |
| CS          | GPIO18       |
| DC          | GPIO19       |
| RST         | GPIO20       |
| BUSY        | GPIO3        |

One button goes between GPIO2 and GND, no resistor. GPIO0 is unused.

Battery level: battery + to GPIO1 through 100k, and GPIO1 to GND through 100k. A 100 nF
capacitor from GPIO1 to GND is optional and steadies the reading. Connect the divider to
the battery, not to 5V or 3V3.

## Using it

| Button     | Reading       | Library                    |
|------------|---------------|----------------------------|
| tap        | next page     | move down, wraps to top    |
| double tap | previous page | move down twice            |
| hold       | go to library | open book / change setting |

A hold registers after 0.6 s, when the LED turns blue. The library opens with the current
book highlighted, so a second hold goes back to it. Page turns start 0.3 s after a tap,
because the reader waits for a possible second one (`DOUBLE_MS`).

## Adding books

1. In the library, choose **Add books (Wi-Fi)**.
2. Join the network shown on the screen (`Reader`, with its password) and open
   http://192.168.4.1. A phone may warn that the network has no internet: stay on it.
3. Pick `.txt` files (UTF-8), then press the button on the reader when done.

On that page you can also save your home Wi-Fi. The reader then joins it next time,
and falls back to its own network if it can't. On your home network anyone can open
the page while the "Add books" screen is showing. It switches off after 10 idle minutes.

EPUB (DRM-free) to txt: `python3 tools/epub2txt.py book.epub -d OUTDIR`

## Battery

- 3 s after the last press the chip goes into light sleep and wakes instantly.
- After 10 minutes it goes into deep sleep. The page stays on the screen, and
  pressing the button wakes it and turns the page. A double tap may count as a single
  tap here, because the chip is still starting up.
- Connected to a computer it stays awake, so test sleep on battery or a plain charger.
- The board's RGB LED chip, regulator and charger draw power even in deep sleep.
- The library shows the battery level. From 15% down, the reading page shows a warning in
  place of the title. The level is estimated from the voltage and reads too high while
  charging. Sending `i` over serial prints the measured voltage.
- The divider itself draws about 0.02 mA all the time.
- Nothing switches the reader off when the battery is empty. Use a LiPo cell with a
  protection circuit.

## Building

From the project folder:

    arduino-cli compile --fqbn esp32:esp32:esp32c6:CDCOnBoot=cdc,PartitionScheme=huge_app \
        --output-dir build/reader_c6 reader_c6
    arduino-cli upload -p /dev/ttyACM0 --fqbn esp32:esp32:esp32c6:CDCOnBoot=cdc,PartitionScheme=huge_app \
        --input-dir build/reader_c6 reader_c6

`partitions.csv` overrides the partition scheme: 1.25 MB firmware, 2.7 MB books. Settings
sit at the end of flash, because every Arduino upload overwrites 8 KB at 0xE000.
If the reader is asleep the port is missing: press the button after plugging in, or hold
BOOT while plugging in.

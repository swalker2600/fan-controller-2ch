# fan-controller-2ch

A 2-channel controller for standard 4-wire PC fans, built on a Wemos D1 mini (ESP8266). Set each fan's speed with the two buttons on the case or from a web page on your phone. The OLED and the web page show each fan's duty cycle and measured RPM, and the settings survive a power loss.

There is also a [4-channel version](https://github.com/swalker2600/fan-controller-4ch) for the ESP32-S3 with a larger display.

![license](https://img.shields.io/badge/license-GPLv3-blue)

| | |
|---|---|
| ![Finished controller](images/photo-front.jpg) | ![Inside the enclosure](images/photo-inside.jpg) |
| **Finished controller** showing fan 1 selected at 100% and fan 2 at 40%. | **Inside**: driver board and XT60 power in the base, D1 mini and OLED in the lid. |
| ![Driver board](images/photo-driver-board.jpg) | ![Driver board wired](images/photo-driver-board-wired.jpg) |
| **Driver board**: one 2N2222 and two resistors per fan, with screw terminals for the fan wires. | **Driver board wired up.** |

## Enclosure

The case is a hinged box made with [HDHingeBox](https://github.com/swalker2600/HDHingeBox): magnet closure, a window for the 0.91" OLED, two 12 mm buttons, an XT60 power inlet and two fan cable slots on the back, and a USB opening on the side for programming.

| | | |
|---|---|---|
| ![Closed](images/render-closed.png) | ![Back](images/render-back.png) | ![Print layout](images/render-print.png) |
| Closed | Back: XT60 power and fan cable slots | Laid out for printing |

- [`scad/fan-controller-2ch-enclosure.scad`](scad/fan-controller-2ch-enclosure.scad) is the OpenSCAD source. It includes the [HDHingeBox](https://github.com/swalker2600/HDHingeBox) library, so install that first: clone it and link it into your OpenSCAD library folder as `HDHingeBox` (see the HDHingeBox README).
- [`stl/fan-controller-2ch-enclosure.stl`](stl/fan-controller-2ch-enclosure.stl) is ready to print (lid and base laid out side by side).

## Wiring

![Wiring diagram](images/wiring.svg)

Each channel has the same small driver. The D1 mini's PWM pin drives a 2N2222 through a 2.2 kΩ base resistor, with a 10 kΩ resistor from the base to ground so the fan runs at full speed if the board is off or resetting. The transistor's collector goes to the fan's PWM wire and pulls it low; the fan has its own pull-up on that wire. Because the transistor inverts the signal, the sketch writes the inverse duty to the pin.

The tach wire goes straight to an input pin using the ESP8266's internal pull-up. If your RPM readings jump around, add a 10 kΩ resistor from the tach pin to 3.3 V.

### Pins

| Function | D1 mini pin | GPIO |
|---|---|---|
| Fan 1 PWM (via 2N2222) | D6 | 12 |
| Fan 2 PWM (via 2N2222) | D5 | 14 |
| Fan 1 tach | D7 | 13 |
| Fan 2 tach | RX | 3 |
| OLED SDA | D2 | 4 |
| OLED SCL | D1 | 5 |
| UP button (to GND) | D4 | 2 |
| DOWN button (to GND) | D3 | 0 |

### 4-pin fan connector

| Pin | Usual wire color | Signal |
|---|---|---|
| 1 | black | GND |
| 2 | yellow | +12 V |
| 3 | green | tach |
| 4 | blue | PWM (25 kHz) |

Fan 2's tach uses the RX pin, which shares the USB serial port, so **turn off the fan power while uploading**.

## Parts

- Wemos D1 mini (ESP8266)
- SSD1306 0.91" 128x32 I2C OLED
- 2 × 12 mm momentary push buttons
- 2 × 2N2222 NPN transistors
- 2 × 2.2 kΩ resistors
- 2 × 10 kΩ resistors
- Small perfboard (I used an ElectroCookie 52 × 82 mm board) and screw terminals
- Mini560 buck converter (5 V output version) to power the D1 mini from the 12 V supply
- XT60 male connector and a 12 V supply for the fans
- 4 × 6 mm magnets and M3 screws for the hinges (see HDHingeBox)

## Software

The sketch is in [`arduino/fan-controller-4wire-2ch`](arduino/fan-controller-4wire-2ch).

1. Install the ESP8266 board package in the Arduino IDE.
2. Install these libraries from the Library Manager: **U8g2** and **Preferences** (by Volodymyr Shymanskyy, the ESP8266 port of the ESP32 library).
3. Open `fan-controller-4wire-2ch.ino` and set `WIFI_SSID` and `WIFI_PASSWORD` at the top.
4. Select **LOLIN(WEMOS) D1 R2 & mini**, turn off the fan power, and upload.

`ledcCompat8266.h` sits next to the sketch and lets the same `ledcAttach()`/`ledcWrite()` calls as the ESP32 version run on the ESP8266.

## Using it

| Buttons | Action |
|---|---|
| UP | raise the selected fan by 5% |
| DOWN | lower the selected fan by 5% |
| UP + DOWN | select the next fan |

The OLED shows one line per fan: `>1  1410/ 40%` means fan 1 is selected, spinning at 1410 RPM, at 40% duty.

Once it joins your Wi-Fi, the serial monitor (115200 baud) prints its address. Open it in a browser for a slider per fan.

| Endpoint | |
|---|---|
| `GET /` | control page |
| `GET /status` | JSON with the IP, selected fan, and RPM and duty for each fan |
| `POST /set?fan=N&duty=D` | set fan N (0-based) to D% (0–100 in 5% steps) |

## License

GPL v3. See [LICENSE](LICENSE).

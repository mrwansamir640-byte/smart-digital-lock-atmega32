# Smart Digital Lock (ATmega32)

A digital door-lock simulation built on an **ATmega32A**. It opens with a **keypad PIN** or a **voice command sent from a phone over Bluetooth (HC-05)**. A 16x2 LCD shows the lock state, LEDs show open/locked, and a buzzer gives feedback.

## Features

- 4-digit to 6-digit PIN from a 4x4 keypad (default PIN: `1234`, stored in EEPROM)
- Voice command through an HC-05 and a phone voice-control app (`open` / `close`)
- LCD messages: `LOCKED`, `ACCESS GRANTED`, `WRONG PIN`, tries left, lockout countdown
- 3 wrong PIN attempts lock the keypad for 30 seconds
- Green LED = open, red LED = locked, buzzer for key presses and errors
- Change the PIN from the keypad while the lock is open (press `A`)
- Optional two-factor mode (PIN **and** voice) with `TWO_FACTOR 1`

## Hardware

| Part | Qty |
|---|---|
| ATmega32A-PU (DIP-40) | 1 |
| 16x2 HD44780 LCD + 10k contrast potentiometer | 1 |
| 4x4 matrix keypad | 1 |
| HC-05 Bluetooth module | 1 |
| Green LED and red LED, 330 ohm resistors | 2 each |
| Active buzzer (5V) | 1 |
| 5V supply (USB charger or 9V battery + 7805) | 1 |
| 0.1 uF ceramic capacitors (104), 100 uF electrolytic | 2 and 1 |
| 10k resistor (RESET pull-up) and reset button | 1 each |
| 1k and 2k resistors (HC-05 RXD divider) | 1 each |
| ESP32 dev board (used as the programmer) | 1 |

## Pin map

| Function | ATmega32 pin |
|---|---|
| Keypad rows R1 to R4 | PA0 to PA3 |
| Keypad columns C1 to C4 | PA4 to PA7 |
| LCD RS, EN | PD2, PD3 |
| LCD D4 to D7 | PD4 to PD7 |
| HC-05 TXD to ATmega | PD0 (RXD) |
| ATmega to HC-05 RXD | PD1 (TXD) through a 1k/2k divider |
| Green LED | PC0 |
| Red LED | PC1 |
| Buzzer | PC6 |

Connect LCD RW to GND. The HC-05 RXD needs the divider: PD1, then 1k to the HC-05 RXD, with 2k from the HC-05 RXD to GND.

## Build

Requires `avr-gcc` (it is included with the Arduino IDE's AVR tools, or Microchip Studio).

```
avr-gcc -mmcu=atmega32 -Os -Wall -o main.elf src/main.c
avr-objcopy -O ihex -R .eeprom main.elf main.hex
```

## Clock

Set `F_CPU` at the top of `main.c` to match the chip's clock:

| Clock | `F_CPU` | Fuses (`lfuse`, `hfuse`) |
|---|---|---|
| Internal 8 MHz | `8000000UL` | `0xE4`, `0xD9` |
| External 16 MHz crystal | `16000000UL` | `0xFF`, `0xC9` |

Do not set the external-crystal fuses unless a crystal is connected, because the chip will stop responding to the programmer.

## Programming with an ESP32 as ISP

1. Upload **File > Examples > 11.ArduinoISP > ArduinoISP** to the ESP32, with `RESET 5`, `LED_HB 25`, `LED_ERR 26`, `LED_PMODE 27`.
2. Wire the ESP32 to the ATmega32:

| ESP32 | ATmega32 pin | Signal |
|---|---|---|
| GPIO23 | 6 | MOSI |
| GPIO19 | 7 | MISO (through a 1k/2k divider when the ATmega runs at 5V) |
| GPIO18 | 8 | SCK |
| GPIO5 | 9 | RESET |
| GND | 11 and 31 | Ground (shared) |

3. Test the connection (it should report signature `0x1e9502`), set the fuses, then upload:

```
avrdude -p m32 -c stk500v1 -P COM5 -b 19200 -v
avrdude -p m32 -c stk500v1 -P COM5 -b 19200 -U lfuse:w:0xE4:m -U hfuse:w:0xD9:m
avrdude -p m32 -c stk500v1 -P COM5 -b 19200 -U flash:w:main.hex
```

Replace `COM5` with your port.

## Usage

| Action | Result |
|---|---|
| Enter PIN, then `#` | Opens if correct |
| `*` | Clears the entry |
| Say or send `open` | Opens through Bluetooth |
| `D` or `close` | Locks immediately |
| `A` while open | Change the PIN |
| 3 wrong PINs | Keypad locked for 30 seconds |

## Limitations

- The HC-05 voice command is plain text from a phone app, so it does not identify who is speaking. Anyone who can send `open` to the module can open the lock.
- This is a demonstration project. Do not use it to secure anything valuable.

## License

MIT, see [LICENSE](LICENSE).

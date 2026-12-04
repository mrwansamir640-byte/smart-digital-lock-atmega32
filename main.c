/*
 * Digital Lock - ATmega32 @ 16 MHz
 * Keypad PIN + Bluetooth voice command (HC-05 / HC-06) + 16x2 LCD + LEDs
 *
 * PIN MAP
 *   Keypad 4x4 : rows PA0-PA3 (outputs), columns PA4-PA7 (inputs, pull-ups)
 *   LCD 16x2   : RS=PD2, EN=PD3, D4..D7=PD4..PD7, RW to GND (4-bit mode)
 *   Bluetooth  : HC-05 TXD -> PD0 (RXD), PD1 (TXD) -> divider -> HC-05 RXD
 *   Green LED  : PC0 (OPEN)
 *   Red LED    : PC1 (LOCKED)
 *   Buzzer     : PC6 (active buzzer)
 *
 * USAGE
 *   Keypad : digits = PIN, '*' = clear, '#' = enter
 *            while OPEN: 'A' = change PIN, 'D' = lock now
 *   Voice  : phone app sends text such as "open" / "close" over Bluetooth
 *   Default PIN: 1234 (stored in EEPROM)
 *
 *   TWO_FACTOR 0 -> PIN OR voice opens the lock
 *   TWO_FACTOR 1 -> PIN AND voice (within FACTOR_WINDOW_S seconds) needed
 */

#define F_CPU 16000000UL

#include <avr/io.h>
#include <avr/eeprom.h>
#include <util/delay.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

/* ---------- settings ---------- */
#define TWO_FACTOR        0
#define PIN_MIN           4
#define PIN_MAX           6
#define OPEN_TIME_S       5
#define LOCKOUT_S         30
#define MAX_TRIES         3
#define FACTOR_WINDOW_S   10
#define VOICE_SECRET      "open"         /* word the phone sends (letters only) */
#define BAUD              9600UL
#define UBRR_VAL          ((F_CPU / (16UL * BAUD)) - 1)

/* ---------- pins ---------- */
#define LED_GREEN   PC0
#define LED_RED     PC1
#define BUZZER      PC6
#define LCD_RS      PD2
#define LCD_EN      PD3

/* ---------- EEPROM ---------- */
static uint8_t EEMEM ee_magic;
static char    EEMEM ee_pin[PIN_MAX + 1];
#define EE_MAGIC 0xA5

/* ---------- state ---------- */
typedef enum { ST_LOCKED, ST_OPEN, ST_LOCKOUT, ST_CHANGE } state_t;

static state_t  state = ST_LOCKED;
static char     pin_buf[PIN_MAX + 1];
static uint8_t  pin_idx = 0;
static uint8_t  tries = 0;
static uint16_t ticks = 0;          /* 1 tick = 10 ms */
#if TWO_FACTOR
static uint8_t  pin_ok = 0, voice_ok = 0;
static uint16_t window = 0;
#endif

#define VOICE_NONE 0
#define VOICE_OPEN 1
#define VOICE_LOCK 2

/* =====================  LCD (HD44780, 4-bit)  ===================== */
static void lcd_nibble(uint8_t n)
{
    PORTD = (PORTD & 0x0F) | (uint8_t)(n << 4);
    PORTD |= (1 << LCD_EN);
    _delay_us(2);
    PORTD &= ~(1 << LCD_EN);
    _delay_us(50);
}

static void lcd_send(uint8_t b, uint8_t rs)
{
    if (rs) PORTD |= (1 << LCD_RS); else PORTD &= ~(1 << LCD_RS);
    lcd_nibble(b >> 4);
    lcd_nibble(b & 0x0F);
}

static void lcd_cmd(uint8_t c)
{
    lcd_send(c, 0);
    if (c == 0x01 || c == 0x02) _delay_ms(2);
}

static void lcd_data(char c) { lcd_send((uint8_t)c, 1); }

static void lcd_init(void)
{
    _delay_ms(50);
    PORTD &= ~(1 << LCD_RS);
    lcd_nibble(0x03); _delay_ms(5);
    lcd_nibble(0x03); _delay_us(150);
    lcd_nibble(0x03);
    lcd_nibble(0x02);               /* switch to 4-bit */
    lcd_cmd(0x28);                  /* 2 lines, 5x8 font */
    lcd_cmd(0x0C);                  /* display on, cursor off */
    lcd_cmd(0x06);                  /* auto-increment */
    lcd_cmd(0x01);                  /* clear */
}

/* print a string on a row, padded to 16 chars (overwrites old text) */
static void lcd_line(uint8_t row, const char *s)
{
    uint8_t n = 0;
    lcd_cmd(0x80 | (row ? 0x40 : 0x00));
    while (*s && n < 16) { lcd_data(*s++); n++; }
    while (n < 16)       { lcd_data(' '); n++; }
}

/* =====================  UART / Bluetooth  ===================== */
static void uart_init(void)
{
    UBRRH = (uint8_t)(UBRR_VAL >> 8);
    UBRRL = (uint8_t)UBRR_VAL;
    UCSRB = (1 << RXEN) | (1 << TXEN);
    UCSRC = (1 << URSEL) | (1 << UCSZ1) | (1 << UCSZ0);   /* 8N1 */
}

static void uart_puts(const char *s)
{
    while (*s) {
        while (!(UCSRA & (1 << UDRE))) ;
        UDR = *s++;
    }
}

/* Reads all pending bytes; looks for the words open / unlock / close / lock.
 * Non-letters (e.g. '*', '#', newline) reset the word buffer, so formats
 * like "*open#" or "open\r\n" both work. */
static uint8_t voice_poll(void)
{
    static char    vbuf[16];
    static uint8_t vlen = 0;
    uint8_t result = VOICE_NONE;

    while (UCSRA & (1 << RXC)) {
        char c = (char)tolower(UDR);
        if (!isalpha((unsigned char)c)) { vlen = 0; vbuf[0] = 0; continue; }

        if (vlen == sizeof(vbuf) - 1) {               /* keep newest chars */
            memmove(vbuf, vbuf + 1, sizeof(vbuf) - 2);
            vlen = sizeof(vbuf) - 2;
        }
        vbuf[vlen++] = c;
        vbuf[vlen] = 0;

        if (strstr(vbuf, VOICE_SECRET) || strstr(vbuf, "unlock")) {
            result = VOICE_OPEN; vlen = 0; vbuf[0] = 0;
        } else if (strstr(vbuf, "close") || strstr(vbuf, "lock")) {
            result = VOICE_LOCK; vlen = 0; vbuf[0] = 0;
        }
    }
    return result;
}

/* =====================  Keypad  ===================== */
static const char keymap[4][4] = {
    {'1', '2', '3', 'A'},
    {'4', '5', '6', 'B'},
    {'7', '8', '9', 'C'},
    {'*', '0', '#', 'D'}
};

static char keypad_scan(void)
{
    for (uint8_t r = 0; r < 4; r++) {
        PORTA = 0xF0 | (uint8_t)(0x0F & ~(1 << r));   /* one row low */
        _delay_us(10);
        uint8_t cols = (PINA >> 4) & 0x0F;
        if (cols != 0x0F) {
            for (uint8_t c = 0; c < 4; c++) {
                if (!(cols & (1 << c))) { PORTA = 0xFF; return keymap[r][c]; }
            }
        }
    }
    PORTA = 0xFF;
    return 0;
}

/* returns a key once per press; needs 2 equal scans (10 ms apart) = debounce */
static char keypad_get(void)
{
    static char prev = 0;
    static uint8_t reported = 0;
    char k = keypad_scan();

    if (k == 0) { reported = 0; prev = 0; return 0; }
    if (k == prev && !reported) { reported = 1; return k; }
    prev = k;
    return 0;
}

/* =====================  Outputs  ===================== */
static void beep(uint16_t ms)
{
    PORTC |= (1 << BUZZER);
    while (ms--) _delay_ms(1);
    PORTC &= ~(1 << BUZZER);
}

static void delay_ms_var(uint16_t ms) { while (ms--) _delay_ms(1); }

static void leds_locked(void) { PORTC |= (1 << LED_RED);  PORTC &= ~(1 << LED_GREEN); }
static void leds_open(void)   { PORTC |= (1 << LED_GREEN); PORTC &= ~(1 << LED_RED);  }

/* =====================  Lock logic  ===================== */
static void show_stars(const char *label)
{
    char line[17];
    uint8_t n = 0;
    while (label[n] && n < 16) { line[n] = label[n]; n++; }
    for (uint8_t i = 0; i < pin_idx && n < 16; i++) line[n++] = '*';
    line[n] = 0;
    lcd_line(1, line);
}

static void show_locked(void)
{
    state = ST_LOCKED;
    pin_idx = 0;
    leds_locked();
    lcd_line(0, "LOCKED");
    show_stars("PIN: ");
}

static void unlock(void)
{
    state = ST_OPEN;
    ticks = OPEN_TIME_S * 100;
    tries = 0;
    pin_idx = 0;
#if TWO_FACTOR
    pin_ok = voice_ok = 0; window = 0;
#endif
    leds_open();
    lcd_line(0, "ACCESS GRANTED");
    lcd_line(1, "Door OPEN");
    uart_puts("OPEN\r\n");
    beep(150);
}

static void lock_now(void)
{
#if TWO_FACTOR
    pin_ok = voice_ok = 0; window = 0;
#endif
    show_locked();
    uart_puts("LOCKED\r\n");
}

static void deny(void)
{
    char line[17];
    tries++;
    pin_idx = 0;
    beep(500);
    for (uint8_t i = 0; i < 3; i++) {               /* blink red LED */
        PORTC &= ~(1 << LED_RED); _delay_ms(100);
        PORTC |=  (1 << LED_RED); _delay_ms(100);
    }
    uart_puts("DENIED\r\n");

    if (tries >= MAX_TRIES) {
        state = ST_LOCKOUT;
        ticks = (uint16_t)LOCKOUT_S * 100;
        lcd_line(0, "TOO MANY TRIES");
        snprintf(line, sizeof line, "Wait %d s", LOCKOUT_S);
        lcd_line(1, line);
    } else {
        snprintf(line, sizeof line, "Tries left: %d", MAX_TRIES - tries);
        lcd_line(0, "WRONG PIN");
        lcd_line(1, line);
        delay_ms_var(1000);
        show_locked();
    }
}

static void submit_pin(void)
{
    char stored[PIN_MAX + 1];
    pin_buf[pin_idx] = 0;
    eeprom_read_block(stored, ee_pin, PIN_MAX + 1);
    stored[PIN_MAX] = 0;

    if (pin_idx >= PIN_MIN && strcmp(pin_buf, stored) == 0) {
#if TWO_FACTOR
        pin_ok = 1; window = FACTOR_WINDOW_S * 100; pin_idx = 0;
        if (voice_ok) {
            unlock();
        } else {
            lcd_line(0, "PIN OK");
            lcd_line(1, "Now say 'open'");
            beep(50);
        }
#else
        unlock();
#endif
    } else {
        deny();
    }
}

/* shared digit / clear handling for PIN entry */
static void pin_key(char k, const char *label)
{
    if (k >= '0' && k <= '9') {
        if (pin_idx < PIN_MAX) pin_buf[pin_idx++] = k;
        beep(20);
        show_stars(label);
    } else if (k == '*') {
        pin_idx = 0;
        beep(20);
        show_stars(label);
    }
}

/* =====================  Main  ===================== */
static void io_init(void)
{
    DDRA  = 0x0F;  PORTA = 0xFF;                           /* keypad */
    DDRC  = (1 << LED_GREEN) | (1 << LED_RED) | (1 << BUZZER);
    PORTC = 0;
    DDRD |= 0xFC;                                          /* PD2..PD7 = LCD */
}

int main(void)
{
    char line[17];

    io_init();
    uart_init();
    lcd_init();

    if (eeprom_read_byte(&ee_magic) != EE_MAGIC) {         /* first run */
        eeprom_update_block("1234", ee_pin, 5);
        eeprom_update_byte(&ee_magic, EE_MAGIC);
    }

    lcd_line(0, "DIGITAL LOCK");
    lcd_line(1, "Starting...");
    delay_ms_var(1000);
    show_locked();

    for (;;) {
        _delay_ms(10);
        char    k = keypad_get();
        uint8_t v = voice_poll();

        switch (state) {

        case ST_LOCKED:
            if (v == VOICE_OPEN) {
#if TWO_FACTOR
                voice_ok = 1; window = FACTOR_WINDOW_S * 100;
                if (pin_ok) { unlock(); break; }
                lcd_line(0, "VOICE OK");
                lcd_line(1, "Now enter PIN");
                beep(50);
#else
                unlock();
                break;
#endif
            }
#if TWO_FACTOR
            if ((pin_ok || voice_ok) && window > 0 && --window == 0) {
                pin_ok = voice_ok = 0;
                show_locked();
            }
#endif
            if (k == '#')      submit_pin();
            else if (k)        pin_key(k, "PIN: ");
            break;

        case ST_OPEN:
            if (v == VOICE_LOCK || k == 'D' || ticks == 0) {
                lock_now();
            } else {
                ticks--;
                if (k == 'A') {
                    state = ST_CHANGE;
                    pin_idx = 0;
                    ticks = 1500;                          /* 15 s timeout */
                    lcd_line(0, "NEW PIN (4-6)");
                    show_stars("");
                }
            }
            break;

        case ST_CHANGE:
            if (ticks == 0) { lock_now(); break; }
            ticks--;
            if (k == '#') {
                if (pin_idx >= PIN_MIN) {
                    pin_buf[pin_idx] = 0;
                    eeprom_update_block(pin_buf, ee_pin, pin_idx + 1);
                    lcd_line(0, "PIN SAVED");
                    lcd_line(1, "");
                    beep(200);
                    delay_ms_var(1000);
                    lock_now();
                } else {
                    beep(300);
                }
            } else if (k) {
                pin_key(k, "");
            }
            break;

        case ST_LOCKOUT:
            /* keys and voice are ignored (voice_poll already drained UART) */
            if (ticks == 0) {
                tries = 0;
                show_locked();
            } else {
                if (ticks % 100 == 0) {
                    snprintf(line, sizeof line, "Wait %d s", ticks / 100);
                    lcd_line(1, line);
                }
                ticks--;
            }
            break;
        }
    }
}

#include <Arduino.h>
#include <avr/io.h>
#include <SoftwareSerial.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t OLED_W = 128, OLED_H = 64;
static const uint8_t UART_RX = 10, UART_TX = 11;
static const uint8_t ENCODER_CLK = 8, ENCODER_DT = 9, BUTTON_PIN = 2;
static const uint32_t UART_BAUD = 38400;
static const uint8_t TEXT_LEN = 48;
static const uint8_t OLED_ADDR = 0x3C;
static const uint8_t OLED_ADDR_ALT = 0x3D;
static const uint16_t DEBOUNCE_MS = 35;


static const uint8_t ENCODER_CLK_MASK = _BV(PB0);
static const uint8_t ENCODER_DT_MASK  = _BV(PB1);

// Change to 1 if clockwise/counter-clockwise volume direction is reversed.
#define ENCODER_INVERT_DIRECTION 0
#define ENCODER_STEP 5

SoftwareSerial esp(UART_RX, UART_TX);
Adafruit_SSD1306 display(OLED_W, OLED_H, &Wire, -1);

static bool oledReady = false;
static bool dirty = true;
static bool connected = false;

static bool playing = false;
static bool paused = false;

static uint8_t volumeLevel = 50;
static uint8_t lastClk = HIGH;
static unsigned long lastButtonChange = 0, lastEdgeUs = 0;
static uint8_t buttonReading = HIGH, buttonStable = HIGH;

static char title[TEXT_LEN] = "-";
static char artist[TEXT_LEN] = "-";
static char line[96];
static uint8_t lineLen = 0;
static bool overflow = false;

static void sendLine(const char *s) {
  esp.println(s);
}

static void sendVolume() {
  esp.print(F("VOL:"));
  esp.println(volumeLevel);
}

static void sendPlayback() {
  sendLine(playing ? "PLAY" : "PAUSE");
}

static void setText(char *dst, const char *src) {
  if (!src || !*src) src = "-";
  strncpy(dst, src, TEXT_LEN - 1);
  dst[TEXT_LEN - 1] = '\0';
  dirty = true;
}

static void receiveLine(char *s) {
  if (!strcmp(s, "BT:1")) {
    connected = true;
    dirty = true;
  } else if (!strcmp(s, "BT:0")) {
    connected = false;
    playing = paused = false;
    setText(title, "-");
    setText(artist, "-");
  } else if (!strcmp(s, "STATUS:PLAYING")) {
    playing = true;
    paused = false;
    dirty = true;
  } else if (!strcmp(s, "STATUS:PAUSED")) {
    playing = false;
    paused = true;
    dirty = true;
  } else if (!strcmp(s, "STATUS:NOT_PLAYING")) {
    playing = paused = false;
    dirty = true;
  } else if (!strncmp(s, "VOLUME:", 7)) {
    char *end = nullptr;
    long newVolume = strtol(s + 7, &end, 10);
    if (end != s + 7 && *end == '\0' && newVolume >= 0 && newVolume <= 100) {
      volumeLevel = (uint8_t)newVolume;
      dirty = true;
    }
  } else if (!strncmp(s, "TITLE:", 6)) {
    setText(title, s + 6);
  } else if (!strncmp(s, "ARTIST:", 7)) {
    setText(artist, s + 7);
  }
}

static void pollUart() {
  while (esp.available()) {
    char c = (char)esp.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (!overflow) {
        line[lineLen] = '\0';
        if (lineLen) receiveLine(line);
      }
      lineLen = 0;
      overflow = false;
    } else if (!overflow) {
      if (lineLen < sizeof(line) - 1) line[lineLen++] = c;
      else overflow = true;
    }
  }
}

static inline void pollEncoder() {
  const uint8_t portSnapshot = PINB;
  const uint8_t clk = (portSnapshot & ENCODER_CLK_MASK) ? HIGH : LOW;
  const uint8_t dt  = (portSnapshot & ENCODER_DT_MASK) ? HIGH : LOW;

  // One volume step on each falling edge of CLK, after a 4 ms contact filter.
  const unsigned long nowUs = micros();
  if (lastClk == HIGH && clk == LOW && (unsigned long)(nowUs - lastEdgeUs) >= 4000UL) {
    lastEdgeUs = nowUs;

    int16_t step = (dt == HIGH) ? ENCODER_STEP : -ENCODER_STEP;
#if ENCODER_INVERT_DIRECTION
    step = -step;
#endif

    int16_t newVolume = (int16_t)volumeLevel + step;
    if (newVolume < 0) newVolume = 0;
    if (newVolume > 100) newVolume = 100;

    if (newVolume != volumeLevel) {
      volumeLevel = (uint8_t)newVolume;
      dirty = true;
      sendVolume();
    }
  }

  lastClk = clk;
}

static bool buttonPressed(uint8_t raw) {
  const unsigned long now = millis();
  if (raw != buttonReading) {
    buttonReading = raw;
    lastButtonChange = now;
  }
  if ((unsigned long)(now - lastButtonChange) >= DEBOUNCE_MS && raw != buttonStable) {
    buttonStable = raw;
    return buttonStable == LOW; // INPUT_PULLUP: pressed = LOW.
  }
  return false;
}

static void pollControls() {
  pollEncoder();

  const uint8_t rawButton = (uint8_t)digitalRead(BUTTON_PIN);
  if (buttonPressed(rawButton)) {
    playing = !playing;
    paused = !playing;
    dirty = true;
    sendPlayback();
  }
}

static void drawText(uint8_t x, uint8_t y, const char *label, const char *value, uint8_t width) {
  display.setCursor(x, y);
  display.print(label);
  char shown[22];
  strncpy(shown, value, width);
  shown[width] = '\0';
  if (strlen(value) > width && width > 3) {
    shown[width - 3] = '.';
    shown[width - 2] = '.';
    shown[width - 1] = '.';
  }
  display.setCursor(x + (uint8_t)(strlen(label) * 6), y);
  display.print(shown);
}

static void redraw() {
  if (!dirty || !oledReady) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  display.setCursor(0, 0);
  display.print(F("BT: "));
  display.print(connected ? F("Connected") : F("Disconnected"));
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);

  display.setCursor(0, 13);
  display.print(F("Status: "));
  display.print(!connected ? F("-") : playing ? F("Playing") : paused ? F("Paused") : F("Not Playing"));

  drawText(0, 26, "Title: ", connected ? title : "-", 14);
  drawText(0, 38, "Artist: ", connected ? artist : "-", 13);

  display.setCursor(0, 49);
  display.print(F("Volume: "));
  display.print(volumeLevel);
  display.print('%');

  display.drawRect(0, 57, 128, 7, SSD1306_WHITE);
  const uint8_t fill = (uint16_t)volumeLevel * 126U / 100U;
  if (fill) display.fillRect(1, 58, fill, 5, SSD1306_WHITE);

  display.display();
  dirty = false;
}

void setup() {

  DDRB &= (uint8_t)~(ENCODER_CLK_MASK | ENCODER_DT_MASK);

  PORTB |= ENCODER_CLK_MASK | ENCODER_DT_MASK;
  lastClk = (PINB & ENCODER_CLK_MASK) ? HIGH : LOW;

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  buttonReading = buttonStable = (uint8_t)digitalRead(BUTTON_PIN);

  esp.begin(UART_BAUD);

  Wire.begin();
  Wire.setClock(100000UL);

  oledReady = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledReady) oledReady = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR_ALT);

  if (oledReady) {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("MP3 Player Ready"));
    display.println(F("Encoder: D8/D9"));
    display.display();
    dirty = true;
  }

  sendVolume();
  sendLine("STATUS?");
}

void loop() {
  pollControls();
  pollUart();
  redraw();
}
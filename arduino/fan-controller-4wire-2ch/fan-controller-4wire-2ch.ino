/*
  2-channel 4-wire PWM fan controller
  ESP8266 (Wemos D1 mini)

  copyright 2026 by steve walker
  released under the GNU GPL v3

  Controls the speed of two standard 4-wire PC fans with the two case
  buttons or from a web page over Wi-Fi. Shows each fan's duty cycle
  (PWM %) and measured speed (RPM) on the OLED and on the web page.
  Settings are saved to flash and restored after a power loss.

  There is also a 4-channel version for the ESP32-S3:
  https://github.com/swalker2600/fan-controller-4ch

  Buttons
    UP          raise the selected fan by 5%
    DOWN        lower the selected fan by 5%
    UP + DOWN   select the next fan

  Web interface
    GET  /                       control page
    GET  /status                 JSON: ip, selected fan, rpm and duty per fan
    POST /set?fan=N&duty=D       set fan N (0-based) to D% (0-100, 5% steps)

  Notes
    - Turn the fan power off while uploading. Fan 2's tach line uses the
      RX pin (GPIO3), which shares the USB serial port.
    - ledcCompat8266.h (in this folder) maps the ESP32 ledcAttach() and
      ledcWrite() calls onto the ESP8266's analogWrite().
    - Preferences on the ESP8266 needs the "Preferences" library by
      Volodymyr Shymanskyy from the Library Manager.

  See README.md for the parts list and wiring diagram.
*/

#include "ledcCompat8266.h"
#include "webpage.h"
#include <Arduino.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <Preferences.h>
#include <U8g2lib.h>
#include <Wire.h>

// ---------------------------------------------------------------
// User settings
// ---------------------------------------------------------------

// Wi-Fi network
const char *WIFI_SSID = "YOURSSID";
const char *WIFI_PASSWORD = "YOURPASSWORD";

constexpr uint8_t NUM_FANS = 2;

// Wemos D1 mini pins (GPIO number, board label in the comment)
constexpr uint8_t SDA_PIN = 4;                 // D2
constexpr uint8_t SCL_PIN = 5;                 // D1
const uint8_t PWM_PINS[NUM_FANS] = { 12, 14 }; // D6, D5
const uint8_t TACH_PINS[NUM_FANS] = { 13, 3 }; // D7, RX (must support interrupts)
constexpr uint8_t UP_BUTTON_PIN = 2;           // D4
constexpr uint8_t DOWN_BUTTON_PIN = 0;         // D3

// Tach pulses per revolution. Most PC fans give 2.
const uint8_t PULSES_PER_REV[NUM_FANS] = { 2, 2 };

// 128x32 SSD1306 OLED. Change the constructor for another display.
U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C oled( U8G2_R0, U8X8_PIN_NONE );

// ---------------------------------------------------------------
// Constants
// ---------------------------------------------------------------

constexpr uint32_t PWM_FREQUENCY = 25000; // 4-wire fan spec: 25 kHz
constexpr uint8_t PWM_RESOLUTION = 8;
constexpr uint32_t PWM_MAX = ( 1UL << PWM_RESOLUTION ) - 1;
constexpr uint32_t RPM_SAMPLE_MS = 1000;
constexpr uint8_t DUTY_STEP = 5;
constexpr uint8_t DEFAULT_DUTY = 50;
constexpr uint32_t DEBOUNCE_MS = 30;
constexpr uint32_t CHORD_WINDOW_MS = 100; // wait this long for a two-button press
constexpr uint32_t DISPLAY_MS = 500;
constexpr uint32_t WIFI_RETRY_MS = 10000;
constexpr char PREF_NAMESPACE[] = "fancontrol";

// ---------------------------------------------------------------
// State
// ---------------------------------------------------------------

ESP8266WebServer server( 80 );
Preferences preferences;

uint8_t dutyPercent[NUM_FANS];
volatile uint32_t tachPulses[NUM_FANS];
uint32_t measuredRPM[NUM_FANS];

uint8_t selectedFan = 0;
uint32_t lastSampleMs = 0;
uint32_t lastWiFiAttemptMs = 0;
bool httpServerStarted = false;

struct Button {
    uint8_t pin;
    bool lastRaw;
    bool stable;
    bool pressedEvent;
    uint32_t changedAt;
};

Button upButton = { UP_BUTTON_PIN, HIGH, HIGH, false, 0 };
Button downButton = { DOWN_BUTTON_PIN, HIGH, HIGH, false, 0 };

// A single button press waits CHORD_WINDOW_MS in case both are pressed.
enum PendingButton : uint8_t { PENDING_NONE, PENDING_UP, PENDING_DOWN };
PendingButton pendingButton = PENDING_NONE;
uint32_t pendingButtonAt = 0;
bool comboHandled = false;

// ---------------------------------------------------------------
// Tach interrupts
// ---------------------------------------------------------------

IRAM_ATTR void tach0ISR() { tachPulses[0] = tachPulses[0] + 1; }
IRAM_ATTR void tach1ISR() { tachPulses[1] = tachPulses[1] + 1; }

void ( *const tachISRs[NUM_FANS] )() = { tach0ISR, tach1ISR };

// ---------------------------------------------------------------
// Settings
// ---------------------------------------------------------------

void loadSettings() {
    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        dutyPercent[i] = DEFAULT_DUTY;
    }

    if( !preferences.begin( PREF_NAMESPACE, true ) ) {
        Serial.println( "Could not open saved settings; using defaults." );
        return;
    }

    uint8_t savedDuty[NUM_FANS];
    if( preferences.getBytesLength( "duty" ) == sizeof( savedDuty ) && preferences.getBytes( "duty", savedDuty, sizeof( savedDuty ) ) == sizeof( savedDuty ) ) {
        for( uint8_t i = 0; i < NUM_FANS; i++ ) {
            if( savedDuty[i] <= 100 && savedDuty[i] % DUTY_STEP == 0 ) {
                dutyPercent[i] = savedDuty[i];
            }
        }
    }

    uint8_t savedSelection = preferences.getUChar( "selected", 0 );
    if( savedSelection < NUM_FANS ) {
        selectedFan = savedSelection;
    }

    preferences.end();
}

void saveSettings() {
    if( !preferences.begin( PREF_NAMESPACE, false ) ) {
        Serial.println( "Could not open settings for saving." );
        return;
    }

    size_t dutyBytes = preferences.putBytes( "duty", dutyPercent, sizeof( dutyPercent ) );
    size_t selectionBytes = preferences.putUChar( "selected", selectedFan );

    if( dutyBytes != sizeof( dutyPercent ) || selectionBytes != 1 ) {
        Serial.println( "Could not save all settings." );
    }

    preferences.end();
}

// ---------------------------------------------------------------
// Fans
// ---------------------------------------------------------------

// The NPN transistor inverts the signal: GPIO HIGH pulls the fan's
// PWM wire LOW, so the GPIO duty is the inverse of the fan duty.
void writeFanDuty( uint8_t fan ) {
    uint32_t fanDuty = ( (uint32_t)dutyPercent[fan] * PWM_MAX + 50 ) / 100;
    ledcWrite( PWM_PINS[fan], PWM_MAX - fanDuty );
}

// Sets a fan's duty, then saves and redraws if anything changed.
void setFanDuty( uint8_t fan, uint8_t duty ) {
    if( duty > 100 ) {
        duty = 100;
    }
    if( duty == dutyPercent[fan] ) {
        return;
    }
    dutyPercent[fan] = duty;
    writeFanDuty( fan );
    saveSettings();
    drawDisplay();
}

void updateRPM( uint32_t now ) {
    uint32_t elapsedMs = now - lastSampleMs;
    if( elapsedMs < RPM_SAMPLE_MS ) {
        return;
    }
    lastSampleMs = now;

    uint32_t pulses[NUM_FANS];
    noInterrupts();
    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        pulses[i] = tachPulses[i];
        tachPulses[i] = 0;
    }
    interrupts();

    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        if( PULSES_PER_REV[i] > 0 ) {
            measuredRPM[i] = (uint32_t)( ( pulses[i] * 60000.0f ) / ( PULSES_PER_REV[i] * (float)elapsedMs ) );
        }
    }
}

// ---------------------------------------------------------------
// Display
// ---------------------------------------------------------------

// One line per fan: ">1  1410/ 40%" (> marks the selected fan)
void drawDisplay() {
    char line[24];

    oled.clearBuffer();
    oled.setFont( u8g2_font_10x20_mf );

    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        snprintf( line, sizeof( line ), "%c%d %5lu/%3u%%", ( i == selectedFan ) ? '>' : ' ', i + 1, (unsigned long)measuredRPM[i], dutyPercent[i] );
        oled.drawStr( 0, ( i + 1 ) * 16 - 1, line );
    }

    oled.sendBuffer();
}

// ---------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------

void updateButton( Button &button, uint32_t now ) {
    button.pressedEvent = false;

    bool raw = digitalRead( button.pin );
    if( raw != button.lastRaw ) {
        button.lastRaw = raw;
        button.changedAt = now;
    }

    if( now - button.changedAt >= DEBOUNCE_MS && raw != button.stable ) {
        button.stable = raw;
        // INPUT_PULLUP: LOW means pressed.
        if( button.stable == LOW ) {
            button.pressedEvent = true;
        }
    }
}

void serviceButtons( uint32_t now ) {
    updateButton( upButton, now );
    updateButton( downButton, now );

    bool bothPressed = ( upButton.stable == LOW ) && ( downButton.stable == LOW );

    if( bothPressed ) {
        // Both buttons select the next fan and cancel any pending
        // single-button change.
        pendingButton = PENDING_NONE;
        if( !comboHandled ) {
            comboHandled = true;
            selectedFan = ( selectedFan + 1 ) % NUM_FANS;
            saveSettings();
            drawDisplay();
        }
        return;
    }

    comboHandled = false;

    if( pendingButton == PENDING_NONE ) {
        if( upButton.pressedEvent ) {
            pendingButton = PENDING_UP;
            pendingButtonAt = now;
        } else if( downButton.pressedEvent ) {
            pendingButton = PENDING_DOWN;
            pendingButtonAt = now;
        }
    }

    // Apply a single-button action once the chord window has passed
    // without the other button being pressed.
    if( pendingButton != PENDING_NONE && now - pendingButtonAt >= CHORD_WINDOW_MS ) {
        uint8_t duty = dutyPercent[selectedFan];
        if( pendingButton == PENDING_UP ) {
            setFanDuty( selectedFan, duty <= 100 - DUTY_STEP ? duty + DUTY_STEP : 100 );
        } else {
            setFanDuty( selectedFan, duty >= DUTY_STEP ? duty - DUTY_STEP : 0 );
        }
        pendingButton = PENDING_NONE;
    }
}

// ---------------------------------------------------------------
// Web server
// ---------------------------------------------------------------

bool parseUnsignedArgument( const String &text, int &value ) {
    if( text.length() == 0 || text.length() > 3 ) {
        return false;
    }
    for( size_t i = 0; i < text.length(); i++ ) {
        if( text[i] < '0' || text[i] > '9' ) {
            return false;
        }
    }
    value = text.toInt();
    return true;
}

void handleRoot() {
    server.sendHeader( "Cache-Control", "no-store" );
    server.send_P( 200, "text/html", INDEX_HTML );
}

void handleStatus() {
    String json;
    json.reserve( 64 + NUM_FANS * 32 );

    json = "{\"ip\":\"";
    json += WiFi.localIP().toString();
    json += "\",\"selected\":";
    json += selectedFan;
    json += ",\"step\":";
    json += DUTY_STEP;
    json += ",\"fans\":[";
    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        if( i > 0 ) {
            json += ',';
        }
        json += "{\"rpm\":";
        json += (unsigned long)measuredRPM[i];
        json += ",\"duty\":";
        json += dutyPercent[i];
        json += '}';
    }
    json += "]}";

    server.sendHeader( "Cache-Control", "no-store" );
    server.send( 200, "application/json", json );
}

void handleSet() {
    int fanIndex;
    int newDuty;

    if( !server.hasArg( "fan" ) || !server.hasArg( "duty" ) ) {
        server.send( 400, "text/plain", "Required: fan and duty" );
        return;
    }
    if( !parseUnsignedArgument( server.arg( "fan" ), fanIndex ) || !parseUnsignedArgument( server.arg( "duty" ), newDuty ) ) {
        server.send( 400, "text/plain", "fan and duty must be numbers" );
        return;
    }
    if( fanIndex >= NUM_FANS || newDuty > 100 || newDuty % DUTY_STEP != 0 ) {
        server.send( 400, "text/plain", "fan must be 0-" + String( NUM_FANS - 1 ) + "; duty must be 0-100 in " + String( DUTY_STEP ) + "% steps" );
        return;
    }

    if( selectedFan != fanIndex ) {
        selectedFan = fanIndex;
        saveSettings();
    }
    setFanDuty( fanIndex, newDuty );
    drawDisplay();

    server.send( 200, "text/plain", "OK" );
}

void handleNotFound() { server.send( 404, "text/plain", "Not found" ); }

void setupWebServerRoutes() {
    server.on( "/", HTTP_GET, handleRoot );
    server.on( "/status", HTTP_GET, handleStatus );
    server.on( "/set", HTTP_POST, handleSet );
    server.onNotFound( handleNotFound );
}

// Starts the web server once Wi-Fi is up, stops it when Wi-Fi drops,
// and retries the connection every WIFI_RETRY_MS.
void serviceWiFiAndWebServer( uint32_t now ) {
    if( WiFi.status() == WL_CONNECTED ) {
        if( !httpServerStarted ) {
            server.begin();
            httpServerStarted = true;
            Serial.print( "Web interface: http://" );
            Serial.println( WiFi.localIP() );
        }
        server.handleClient();
        return;
    }

    if( httpServerStarted ) {
        server.stop();
        httpServerStarted = false;
        Serial.println( "Wi-Fi disconnected; web server stopped." );
    }

    if( now - lastWiFiAttemptMs >= WIFI_RETRY_MS ) {
        lastWiFiAttemptMs = now;
        Serial.println( "Retrying Wi-Fi connection..." );
        WiFi.disconnect();
        WiFi.begin( WIFI_SSID, WIFI_PASSWORD );
    }
}

// ---------------------------------------------------------------
// Setup and loop
// ---------------------------------------------------------------

void setup() {
    Serial.begin( 115200 );

    loadSettings();

    Wire.begin( SDA_PIN, SCL_PIN );
    oled.begin();

    pinMode( UP_BUTTON_PIN, INPUT_PULLUP );
    pinMode( DOWN_BUTTON_PIN, INPUT_PULLUP );

    for( uint8_t i = 0; i < NUM_FANS; i++ ) {
        if( !ledcAttach( PWM_PINS[i], PWM_FREQUENCY, PWM_RESOLUTION ) ) {
            Serial.printf( "PWM setup failed on GPIO %u\n", PWM_PINS[i] );
        }
        writeFanDuty( i );

        // The fan's tach output is open collector. The internal pull-up
        // is usually enough; add an external one to 3.3V if the reading
        // is unstable.
        pinMode( TACH_PINS[i], INPUT_PULLUP );
        attachInterrupt( digitalPinToInterrupt( TACH_PINS[i] ), tachISRs[i], RISING );
    }

    setupWebServerRoutes();

    Serial.print( "Connecting to Wi-Fi: " );
    Serial.println( WIFI_SSID );
    WiFi.mode( WIFI_STA );
    WiFi.setAutoReconnect( true );
    WiFi.begin( WIFI_SSID, WIFI_PASSWORD );

    uint32_t now = millis();
    lastWiFiAttemptMs = now;
    lastSampleMs = now;
    upButton.changedAt = now;
    downButton.changedAt = now;

    drawDisplay();
}

void loop() {
    static uint32_t lastDisplayMs = 0;
    uint32_t now = millis();

    serviceButtons( now );
    updateRPM( now );
    serviceWiFiAndWebServer( now );

    if( now - lastDisplayMs >= DISPLAY_MS ) {
        lastDisplayMs = now;
        drawDisplay();
    }
}

/*
  ESP8266 shim for the ESP32 Arduino core 3.x LEDC API.

  Lets the sketch call ledcAttach(pin, freq, bits) and
  ledcWrite(pin, duty) on an ESP8266 by mapping them onto
  analogWriteFreq(), analogWriteRange() and analogWrite().
  The ESP8266 has one PWM frequency and range for all pins, so
  the last ledcAttach() call sets them for every channel.
*/

#pragma once
#include <Arduino.h>

#if !defined( ESP8266 )
#error "This compatibility shim is for ESP8266 only"
#endif

namespace LedcCompat8266 {
inline uint32_t &maxDuty() {
    static uint32_t value = 255;
    return value;
}
} // namespace LedcCompat8266

inline bool ledcAttach( uint8_t pin, uint32_t frequency, uint8_t resolutionBits ) {
    if( resolutionBits < 4 || resolutionBits > 16 || frequency < 100 || frequency > 40000 ) {
        return false;
    }

    LedcCompat8266::maxDuty() = ( 1UL << resolutionBits ) - 1;
    analogWriteRange( LedcCompat8266::maxDuty() );
    analogWriteFreq( frequency );
    pinMode( pin, OUTPUT );
    analogWrite( pin, 0 );
    return true;
}

inline bool ledcWrite( uint8_t pin, uint32_t duty ) {
    if( duty > LedcCompat8266::maxDuty() ) {
        duty = LedcCompat8266::maxDuty();
    }
    analogWrite( pin, duty );
    return true;
}

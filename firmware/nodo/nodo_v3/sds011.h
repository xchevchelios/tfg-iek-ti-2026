/*
 * SDS011 sin librerias externas (la "SDS011 sensor Library" cambia de API
 * segun la version: en unas begin() recibe un HardwareSerial y en otras no).
 *
 * Protocolo del sensor (hoja de datos de Nova Fitness), UART 9600 8N1:
 *   Medicion (sensor -> ESP32), 10 bytes, una por segundo mientras trabaja:
 *     AA C0 PM25_L PM25_H PM10_L PM10_H ID1 ID2 CS AB
 *     PM = (H*256 + L) / 10 en ug/m3; CS = suma de los bytes 2 a 7 (& 0xFF)
 *   Dormir / despertar (ESP32 -> sensor), 19 bytes:
 *     AA B4 06 01 MODO 00x10 FF FF CS AB   (MODO 0 = dormir, 1 = trabajar)
 *     CS = suma de los bytes 2 a 16 (& 0xFF)
 *
 * El analizador de tramas (Sds011Analizador) es logica pura y se prueba en
 * la computadora; la clase Sds011 solo le pasa los bytes de la UART.
 */
#ifndef SDS011_PROPIO_H
#define SDS011_PROPIO_H

#include <stdint.h>

struct Sds011Analizador {
  uint8_t buf[10];
  uint8_t n = 0;

  // Devuelve true cuando completa una medicion valida.
  bool empujar(uint8_t b, float* pm25, float* pm10) {
    if (n == 0 && b != 0xAA) return false;
    if (n == 1 && b != 0xC0) { n = (b == 0xAA) ? 1 : 0; return false; }
    buf[n++] = b;
    if (n < 10) return false;
    n = 0;
    if (buf[9] != 0xAB) return false;
    uint8_t cs = 0;
    for (uint8_t i = 2; i <= 7; i++) cs += buf[i];
    if (cs != buf[8]) return false;
    *pm25 = (float)(buf[2] | (buf[3] << 8)) / 10.0f;
    *pm10 = (float)(buf[4] | (buf[5] << 8)) / 10.0f;
    return true;
  }
};

// Arma el comando de dormir (trabajar = false) o despertar (true).
inline void sds011Comando(bool trabajar, uint8_t salida[19]) {
  salida[0] = 0xAA; salida[1] = 0xB4; salida[2] = 0x06; salida[3] = 0x01;
  salida[4] = trabajar ? 1 : 0;
  for (uint8_t i = 5; i <= 14; i++) salida[i] = 0x00;
  salida[15] = 0xFF; salida[16] = 0xFF;   // a todos los sensores del bus
  uint8_t cs = 0;
  for (uint8_t i = 2; i <= 16; i++) cs += salida[i];
  salida[17] = cs;
  salida[18] = 0xAB;
}

#ifdef ARDUINO
#include <Arduino.h>

class Sds011 {
 public:
  void begin(HardwareSerial* puerto, int8_t rx, int8_t tx) {
    puerto_ = puerto;
    puerto_->begin(9600, SERIAL_8N1, rx, tx);
  }

  // Igual que la libreria: 0 si leyo una medicion nueva, 1 si no. Consume
  // todo lo que haya en la UART y se queda con la ultima medicion valida.
  int read(float* pm25, float* pm10) {
    bool hubo = false;
    while (puerto_->available()) {
      float a, b;
      if (analizador_.empujar((uint8_t)puerto_->read(), &a, &b)) {
        *pm25 = a;
        *pm10 = b;
        hubo = true;
      }
    }
    return hubo ? 0 : 1;
  }

  void sleep()  { enviar(false); }
  void wakeup() { enviar(true); }

 private:
  void enviar(bool trabajar) {
    uint8_t cmd[19];
    sds011Comando(trabajar, cmd);
    puerto_->write(cmd, sizeof(cmd));
    puerto_->flush();
  }

  HardwareSerial* puerto_ = nullptr;
  Sds011Analizador analizador_;
};
#endif

#endif

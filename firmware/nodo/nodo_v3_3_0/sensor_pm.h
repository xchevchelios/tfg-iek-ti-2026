/*
 * SDS011 en MODO CONSULTA (query), sin librerias externas. Desde la 3.2.0.
 *
 * En modo consulta el sensor no manda nada por su cuenta: entrega UNA
 * medicion cada vez que se le pide (comando 0x04). Ademas, cada orden de
 * dormir / despertar / cambiar de modo se confirma leyendo la respuesta del
 * sensor (trama AA C5) y se reintenta si no llega: asi queda en el log si
 * el SDS011 de verdad se fue a dormir.
 *
 * Protocolo (Laser Dust Sensor Control Protocol V1.3, Nova Fitness),
 * UART 9600 8N1:
 *   Comando (ESP32 -> sensor), 19 bytes:
 *     AA B4 CMD D1..D12 FF FF CS AB      CS = suma de los bytes 2 a 16
 *       CMD 02: modo de reporte  D1=1 (fijar) D2=0 activo / 1 consulta
 *       CMD 04: pedir medicion   (D1..D12 = 0)
 *       CMD 06: dormir/trabajar  D1=1 (fijar) D2=0 dormir / 1 trabajar
 *   Respuesta (sensor -> ESP32), 10 bytes:
 *     AA C0 PM25_L PM25_H PM10_L PM10_H ID1 ID2 CS AB   medicion
 *     AA C5 CMD D1 D2 D3 ID1 ID2 CS AB                  confirmacion
 *     CS = suma de los bytes 2 a 7
 *
 * El modo de reporte el sensor lo guarda en su memoria: alcanza con fijarlo
 * una vez, pero se repite en cada arranque por si cambian el sensor.
 */
#ifndef SENSOR_PM_H
#define SENSOR_PM_H

#include <Arduino.h>

class SensorPM {
 public:
  void begin(HardwareSerial* puerto, int8_t rx, int8_t tx) {
    puerto_ = puerto;
    puerto_->begin(9600, SERIAL_8N1, rx, tx);
  }

  // Ordenes con confirmacion: true si el sensor respondio. Bloquean como
  // mucho INTENTOS * ESPERA_MS (llamarlas solo desde la tarea de sensores
  // o desde setup).
  bool modoConsulta() { return ordenConfirmada(0x02, 1, 1); }
  bool despertar()    { return ordenConfirmada(0x06, 1, 1); }
  bool dormir()       { return ordenConfirmada(0x06, 1, 0); }

  // Pide una medicion; la respuesta llega en ~100 ms y la toma leer().
  void consultar() { enviar(0x04, 0, 0); }

  // No bloquea. true si entre lo que habia en la UART llego una medicion
  // valida (se queda con la ultima).
  bool leer(float* pm25, float* pm10) {
    bool hubo = false;
    uint8_t t[10];
    while (siguienteTrama(t)) {
      if (t[1] == 0xC0) {
        *pm25 = (float)(t[2] | (t[3] << 8)) / 10.0f;
        *pm10 = (float)(t[4] | (t[5] << 8)) / 10.0f;
        hubo = true;
      }
    }
    return hubo;
  }

  void vaciar() {
    while (puerto_->available()) puerto_->read();
    n_ = 0;
  }

 private:
  static const uint8_t  INTENTOS = 3;
  static const uint16_t ESPERA_MS = 700;

  void enviar(uint8_t cmd, uint8_t d1, uint8_t d2) {
    uint8_t c[19] = {0xAA, 0xB4, cmd, d1, d2};   // el resto en 0
    c[15] = 0xFF; c[16] = 0xFF;                  // a cualquier sensor del bus
    uint8_t cs = 0;
    for (uint8_t i = 2; i <= 16; i++) cs += c[i];
    c[17] = cs;
    c[18] = 0xAB;
    puerto_->write(c, sizeof(c));
    puerto_->flush();
  }

  bool ordenConfirmada(uint8_t cmd, uint8_t d1, uint8_t d2) {
    for (uint8_t intento = 0; intento < INTENTOS; intento++) {
      vaciar();
      enviar(cmd, d1, d2);
      const uint32_t t0 = millis();
      uint8_t t[10];
      while (millis() - t0 < ESPERA_MS) {
        while (siguienteTrama(t)) {
          if (t[1] == 0xC5 && t[2] == cmd && t[3] == d1 && t[4] == d2) return true;
        }
        delay(10);
      }
    }
    return false;
  }

  // Arma tramas de 10 bytes AA (C0|C5) ... CS AB con checksum valido.
  bool siguienteTrama(uint8_t salida[10]) {
    while (puerto_->available()) {
      const uint8_t b = (uint8_t)puerto_->read();
      if (n_ == 0 && b != 0xAA) continue;
      if (n_ == 1 && b != 0xC0 && b != 0xC5) { n_ = (b == 0xAA) ? 1 : 0; continue; }
      buf_[n_++] = b;
      if (n_ < 10) continue;
      n_ = 0;
      if (buf_[9] != 0xAB) continue;
      uint8_t cs = 0;
      for (uint8_t i = 2; i <= 7; i++) cs += buf_[i];
      if (cs != buf_[8]) continue;
      memcpy(salida, buf_, 10);
      return true;
    }
    return false;
  }

  HardwareSerial* puerto_ = nullptr;
  uint8_t buf_[10];
  uint8_t n_ = 0;
};

#endif

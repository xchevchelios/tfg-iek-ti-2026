/*
 * consola.h — monitor serie remoto (2.0.3).
 *
 * `Log` se usa igual que `Serial` (print, println, printf): escribe en el
 * puerto serie como siempre y ademas guarda el texto en un buffer circular.
 * La tarea de red saca de ahi linea por linea y la publica en el topic
 * gateway/log (no retenido), que se ve en el panel, pestania Trafico MQTT.
 *
 * Lo que se imprime antes de tener red (el arranque) queda en el buffer y
 * se publica al conectar. Si el buffer se llena se pisan las lineas mas
 * viejas y se avisa cuantos bytes se perdieron.
 *
 * La pueden usar los dos nucleos a la vez: el buffer esta protegido con
 * una seccion critica.
 */
#ifndef CONSOLA_H
#define CONSOLA_H

#include <Arduino.h>

class Consola : public Print {
 public:
  static const size_t TAM = 8192;       // bytes de historia
  static const size_t LINEA_MAX = 240;  // una linea mas larga se parte

  size_t write(uint8_t c) override {
    Serial.write(c);
    portENTER_CRITICAL(&mux_);
    meter(c);
    portEXIT_CRITICAL(&mux_);
    return 1;
  }

  size_t write(const uint8_t* datos, size_t n) override {
    Serial.write(datos, n);
    portENTER_CRITICAL(&mux_);
    for (size_t i = 0; i < n; i++) meter(datos[i]);
    portEXIT_CRITICAL(&mux_);
    return n;
  }

  // Saca la proxima linea completa (sin el '\n' ni '\r') a `salida`.
  // Devuelve su largo, o -1 si todavia no hay ninguna completa. Una linea
  // de mas de LINEA_MAX caracteres sale partida.
  int sacarLinea(char* salida, size_t max) {
    int largo = -1;
    portENTER_CRITICAL(&mux_);
    if (perdidos_) {
      largo = snprintf(salida, max, "[consola] se perdieron %u bytes (buffer lleno)", (unsigned)perdidos_);
      perdidos_ = 0;
    } else {
      size_t n = 0, i = cola_;
      bool completa = false;
      while (i != cabeza_ && n < max - 1 && n < LINEA_MAX) {
        const char c = buf_[i];
        i = (i + 1) % TAM;
        if (c == '\n') { completa = true; break; }
        if (c != '\r') salida[n++] = c;
      }
      if (completa || n >= LINEA_MAX || n >= max - 1) {
        cola_ = i;
        salida[n] = '\0';
        largo = (int)n;
      }
    }
    portEXIT_CRITICAL(&mux_);
    return largo;
  }

 private:
  void meter(uint8_t c) {
    buf_[cabeza_] = (char)c;
    cabeza_ = (cabeza_ + 1) % TAM;
    if (cabeza_ == cola_) {             // lleno: se descarta el byte mas viejo
      cola_ = (cola_ + 1) % TAM;
      perdidos_++;
    }
  }

  char buf_[TAM];
  size_t cabeza_ = 0, cola_ = 0;
  uint32_t perdidos_ = 0;
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

#endif

/*
 * Junta en una rafaga los bytes que entrega el modulo LoRa por UART.
 *
 * COPIA IDENTICA en firmware/gateway/gateway_v3/ y firmware/nodo_v3/.
 *
 * El E220 entrega cada paquete recibido como una rafaga continua de bytes
 * (a 9600 baudios, uno por milisegundo). Un silencio de mas de SILENCIO_MS
 * marca el fin del paquete (el mismo criterio que Modbus RTU). A diferencia
 * del ensamblador v2, no exige un largo fijo: la rafaga completa se entrega
 * a interpretarRafaga() (protocolo.h), que la reconoce por marca y largo,
 * con o sin el byte RSSI del final.
 *
 * Logica pura, sin Arduino: se prueba en la computadora.
 */
#ifndef RECEPTOR_H
#define RECEPTOR_H

#include <stdint.h>
#include <string.h>

class Receptor {
 public:
  static const uint32_t SILENCIO_MS = 20;
  static const unsigned TAM = 96;   // la trama mas larga es MEDIR con 32 nodos + RSSI (42)

  Receptor() : n_(0), ultimo_(0), desbordes_(0) {}

  // Agrega un byte recibido.
  void empujar(uint8_t b, uint32_t ahora_ms) {
    if (n_ > 0 && (uint32_t)(ahora_ms - ultimo_) > SILENCIO_MS) {
      // Quedo una rafaga sin retirar: se reemplaza (no deberia pasar si se
      // llama a listo() en cada vuelta).
      n_ = 0;
    }
    ultimo_ = ahora_ms;
    if (n_ < TAM) buf_[n_++] = b;
    else desbordes_++;
  }

  // Si hay una rafaga terminada (silencio de SILENCIO_MS desde su ultimo
  // byte), la copia en `salida` (hasta TAM bytes), devuelve su largo y la
  // retira. Si no, devuelve 0.
  unsigned listo(uint32_t ahora_ms, uint8_t* salida) {
    if (n_ == 0 || (uint32_t)(ahora_ms - ultimo_) <= SILENCIO_MS) return 0;
    const unsigned n = n_;
    memcpy(salida, buf_, n);
    n_ = 0;
    return n;
  }

  void reiniciar() { n_ = 0; }
  bool vacio() const { return n_ == 0; }
  uint32_t desbordes() const { return desbordes_; }

 private:
  uint8_t  buf_[TAM];
  unsigned n_;
  uint32_t ultimo_;
  uint32_t desbordes_;
};

#endif

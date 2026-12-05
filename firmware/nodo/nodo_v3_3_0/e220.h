/*
 * Configuracion que tiene que tener el E220 del nodo: logica pura, sin
 * hardware (se prueba en la computadora).
 *
 * Registros (lectura C1 00 06 en modo configuracion, M0 = M1 = 1):
 *   00 ADDH  01 ADDL            direccion: NO se toca
 *   02 REG0  bits 7-5 UART      011 = 9600
 *            bits 4-3 paridad   00  = 8N1
 *            bits 2-0 aire      000/001/010 = 2,4 kbps (SF9)
 *   03 REG1  bits 1-0 potencia  E220-400T30D: 00 = 30, 01 = 27, 10 = 24, 11 = 21 dBm
 *                               E220-400T22D: 00 = 22, 01 = 17, 10 = 13, 11 = 10 dBm
 *            el resto (subpaquete, ruido ambiente) NO se toca
 *   04 REG2  canal              NO se toca
 *   05 REG3  bit 7 byte RSSI    1 = el modulo agrega el RSSI a cada paquete
 *            bit 6 transmision  0 = transparente (1 seria "fija", con direccion)
 *            el resto (LBT, WOR) NO se toca
 */
#ifndef E220_H
#define E220_H

#include <stdint.h>

// Modulo montado. Solo cambia la tabla con que se informa la potencia en la
// pagina y el monitor: el codigo 3 es la potencia minima de los dos modelos.
const bool E220_ES_T30D = true;

// Potencia de transmision deseada: 3 = 21 dBm en el E220-400T30D
// (en el E220-400T22D el mismo codigo da 10 dBm).
const uint8_t E220_POTENCIA = 3;

struct RegistrosE220 {
  uint8_t addh, addl, reg0, reg1, reg2, reg3;
};

inline RegistrosE220 registrosDeseados(const RegistrosE220& r) {
  RegistrosE220 d = r;
  uint8_t aire = r.reg0 & 0x07;
  if (aire > 2) aire = 2;                       // 2,4 kbps
  d.reg0 = (uint8_t)((0x03 << 5) | aire);       // 9600 8N1
  d.reg1 = (uint8_t)((r.reg1 & ~0x03) | (E220_POTENCIA & 0x03));
  d.reg3 = (uint8_t)((r.reg3 | 0x80) & ~0x40);  // RSSI si, transparente
  return d;
}

inline bool registrosIguales(const RegistrosE220& a, const RegistrosE220& b) {
  return a.addh == b.addh && a.addl == b.addl && a.reg0 == b.reg0 && a.reg1 == b.reg1 &&
         a.reg2 == b.reg2 && a.reg3 == b.reg3;
}

inline int potenciaDbm(uint8_t reg1) {
  static const int T30D[] = {30, 27, 24, 21};
  static const int T22D[] = {22, 17, 13, 10};
  return (E220_ES_T30D ? T30D : T22D)[reg1 & 0x03];
}

inline const char* textoAire(uint8_t reg0) {
  static const char* const AIRE[] = {"2,4k", "2,4k", "2,4k", "4,8k", "9,6k", "19,2k", "38,4k", "62,5k"};
  return AIRE[reg0 & 0x07];
}

#endif

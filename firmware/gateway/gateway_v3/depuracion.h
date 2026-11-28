/*
 * depuracion.h — modo debug LoRa del gateway, controlado por MQTT.
 *
 * Hace lo mismo que el sketch de prueba "pedir dato por LoRa": cada
 * `periodo_ms` le manda al nodo elegido el pedido ENVIAR normal, espera la
 * respuesta hasta `timeout_ms` y cuenta la tasa de respuestas. Sirve para
 * probar la comunicacion LoRa: los nodos no necesitan ningun cambio (para
 * ellos es un pedido como cualquier otro) y no se les ordena medir.
 *
 * Mientras dura, las rondas normales quedan en pausa (hay un solo canal).
 * Termina solo al cumplirse `duracion_s`, para que la red no quede en
 * debug por olvido.
 *
 * Logica pura, sin E/S: se prueba en la PC.
 */
#ifndef DEPURACION_H
#define DEPURACION_H

#include <stdint.h>

struct ConfigDebug {
  bool     activo;
  uint8_t  nodo;           // 1 a 254
  uint16_t periodo_ms;     // un pedido cada tanto
  uint16_t timeout_ms;     // espera maxima de la respuesta
  uint16_t duracion_s;     // se apaga solo pasado este tiempo
};

const ConfigDebug DEBUG_POR_DEFECTO = {false, 1, 5000, 4000, 600};

const uint16_t DBG_PERIODO_MIN_MS = 1000, DBG_PERIODO_MAX_MS = 60000;
const uint16_t DBG_TIMEOUT_MIN_MS = 500;
const uint16_t DBG_DURACION_MIN_S = 60, DBG_DURACION_MAX_S = 3600;
// Hueco minimo entre el fin de la espera y el pedido siguiente.
const uint16_t DBG_HUECO_MIN_MS   = 100;

inline const char* validarDebug(const ConfigDebug& c) {
  if (!c.activo) return nullptr;   // detener siempre vale
  if (c.nodo < 1 || c.nodo > 254) return "nodo fuera de rango (1 a 254)";
  if (c.periodo_ms < DBG_PERIODO_MIN_MS || c.periodo_ms > DBG_PERIODO_MAX_MS)
    return "periodo_ms fuera de rango (1000 a 60000)";
  if (c.timeout_ms < DBG_TIMEOUT_MIN_MS || (uint32_t)c.timeout_ms + DBG_HUECO_MIN_MS > c.periodo_ms)
    return "timeout_ms fuera de rango (500 a periodo_ms - 100)";
  if (c.duracion_s < DBG_DURACION_MIN_S || c.duracion_s > DBG_DURACION_MAX_S)
    return "duracion_s fuera de rango (60 a 3600)";
  return nullptr;
}

enum AccionDebug : uint8_t { D_NADA, D_PEDIR, D_SIN_RESPUESTA, D_FIN };
enum MotivoFin   : uint8_t { FIN_NINGUNO, FIN_DETENIDO, FIN_DURACION };

class Depurador {
 public:
  bool activo() const { return activo_; }

  void iniciar(const ConfigDebug& c, uint32_t ahora) {
    cfg_ = c;
    activo_ = true;
    inicio_ = ahora;
    fin_ = ahora + (uint32_t)c.duracion_s * 1000UL;
    proxPedido_ = ahora;                 // el primero, ya
    esperando_ = false;
    pedidos_ = respuestas_ = 0;
    motivo_ = FIN_NINGUNO;
  }

  void detener() {
    if (!activo_) return;
    terminar(FIN_DETENIDO);
  }

  AccionDebug tick(uint32_t ahora) {
    if (!activo_) return D_NADA;
    if (esperando_) {
      if (ahora - tPedido_ < cfg_.timeout_ms) return D_NADA;
      esperando_ = false;
      return D_SIN_RESPUESTA;
    }
    if ((int32_t)(ahora - fin_) >= 0) {
      terminar(FIN_DURACION);
      return D_FIN;
    }
    if ((int32_t)(ahora - proxPedido_) >= 0) {
      pedidos_++;
      tPedido_ = ahora;
      esperando_ = true;
      proxPedido_ += cfg_.periodo_ms;
      if ((int32_t)(ahora - proxPedido_) >= 0) proxPedido_ = ahora + cfg_.periodo_ms;
      return D_PEDIR;
    }
    return D_NADA;
  }

  // Devuelve true si es la respuesta que se esperaba (y la cuenta).
  bool recibir(uint8_t idNodo, uint32_t ahora) {
    if (!activo_ || !esperando_ || idNodo != cfg_.nodo) return false;
    esperando_ = false;
    respuestas_++;
    latencia_ = ahora - tPedido_;
    return true;
  }

  const ConfigDebug& config() const { return cfg_; }
  bool esperando() const { return esperando_; }
  uint32_t pedidos() const { return pedidos_; }
  uint32_t respuestas() const { return respuestas_; }
  uint32_t latencia() const { return latencia_; }
  uint32_t restante_ms(uint32_t ahora) const {
    return activo_ && (int32_t)(fin_ - ahora) > 0 ? fin_ - ahora : 0;
  }
  MotivoFin motivo() const { return motivo_; }

 private:
  void terminar(MotivoFin m) {
    activo_ = false;
    esperando_ = false;
    motivo_ = m;
  }

  ConfigDebug cfg_ = DEBUG_POR_DEFECTO;
  bool     activo_ = false, esperando_ = false;
  uint32_t inicio_ = 0, fin_ = 0, proxPedido_ = 0, tPedido_ = 0;
  uint32_t pedidos_ = 0, respuestas_ = 0, latencia_ = 0;
  MotivoFin motivo_ = FIN_NINGUNO;
};

#endif

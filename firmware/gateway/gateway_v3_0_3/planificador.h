/*
 * Planificador de rondas del gateway: logica pura, sin hardware.
 *
 * Decide en cada instante que hay que transmitir, y lleva la cuenta de que
 * paso con cada nodo en la ronda. El .ino solo traduce sus decisiones a
 * bytes por la UART. Al no depender de Arduino, se prueba en la computadora
 * con firmware/pruebas, simulando el tiempo.
 *
 * Una ronda:
 *   ESPERA    hasta la hora de la proxima ronda
 *   MIDIENDO  difunde MEDIR y espera los ACK (v3); si falta alguno, la
 *             repite solo para los que faltan, hasta N_COPIAS_MEDIR veces.
 *             Despues espera la ventana de medicion
 *   PIDIENDO  pide el dato a un nodo y espera respuesta o timeout; si no
 *             contesta, se lo vuelve a pedir hasta `reintentos` veces
 *             (parametro configurable, 0 a MAX_REINTENTOS)
 *   PAUSA     breve silencio antes de pedirle al siguiente
 *   CIERRE    informa el resultado y vuelve a ESPERA
 *
 * Las rondas arrancan a intervalos fijos de `periodo_s`, contados desde el
 * inicio de la anterior y no desde su fin: asi el periodo no se estira con
 * la cantidad de nodos. Si una ronda se pasa del periodo, la siguiente
 * arranca apenas termina, y la ronda queda marcada como excedida.
 *
 * Configuracion nueva (3.0.2): se aplica apenas el planificador esta en
 * ESPERA, sin esperar a que se cumpla el periodo viejo. Si llega a mitad de
 * una ronda, se aplica cuando esa ronda termina. Si cambia `periodo_s`, la
 * proxima ronda se recalcula con el nuevo, contado desde el inicio de la
 * ultima ronda; si ese momento ya paso, arranca enseguida. Ejemplo: de 3600
 * a 300 s, 20 min despues de la ultima ronda -> arranca ya; de 300 a 3600 s
 * -> arranca 1 h despues del inicio de la ultima.
 */
#ifndef PLANIFICADOR_H
#define PLANIFICADOR_H

#include <stdint.h>
#include <string.h>
#include "protocolo.h"

const uint8_t MAX_NODOS = 32;   // el mismo tope que api/configuracion_red.py

struct ParametrosRed {
  uint16_t periodo_s;
  uint8_t  estabilizacion_s;
  uint16_t timeout_ms;
  bool     publicar;
  uint8_t  reintentos;   // pedidos extra a un nodo que no contesta
  uint16_t pausa_reintento_ms;   // entre un timeout y el reintento siguiente
};

// Como era ParametrosRed antes de `pausa_reintento_ms` (clave "params2").
struct ParametrosRedV2 {
  uint16_t periodo_s;
  uint8_t  estabilizacion_s;
  uint16_t timeout_ms;
  bool     publicar;
  uint8_t  reintentos;
};

// Como era ParametrosRed antes de `reintentos`: para no perder lo guardado
// en la NVS al actualizar el firmware.
struct ParametrosRedV1 {
  uint16_t periodo_s;
  uint8_t  estabilizacion_s;
  uint16_t timeout_ms;
  bool     publicar;
};

const ParametrosRed PARAMETROS_POR_DEFECTO = {300, 30, 3000, true, 10, 100};

// Rango de la pausa entre reintentos: un pedido cada timeout + pausa.
const uint16_t PAUSA_REINTENTO_MIN_MS = 100;
const uint16_t PAUSA_REINTENTO_MAX_MS = 30000;

// Los mismos rangos que valida gestor.py. El firmware los vuelve a validar
// porque es la ultima barrera: ningun mensaje puede dejarlo saturando el canal.
const uint16_t PERIODO_MIN_S  = 60,  PERIODO_MAX_S  = 3600;
const uint8_t  ESTAB_MIN_S    = 15,  ESTAB_MAX_S    = 60;
const uint16_t TIMEOUT_MIN_MS = 500, TIMEOUT_MAX_MS = 5000;

// Entre el fin teorico de la ventana y el primer pedido: cubre la ultima
// lectura del DHT21 y el cierre de la ventana en el nodo.
const uint32_t MARGEN_MEDICION_MS   = 2000;
// MEDIR se difunde y se espera el ACK de cada nodo (protocolo v3), cada uno
// en su turno (ventanaAck_ms en protocolo.h). Si falta alguno se repite,
// listando solo a los que faltan, hasta N_COPIAS_MEDIR veces en total. Un
// nodo v2 no acusa nunca: con el se mandan las 4 copias, como en la 2.x.
// Un nodo que ya escucho una copia tiene la ventana abierta e ignora las
// demas: no mide de mas. Solo empieza a medir con una copia tardia el que
// perdio las anteriores, y por eso se espera la ventana contada desde la
// ultima copia enviada.
const uint8_t  N_COPIAS_MEDIR       = 4;
const uint32_t PAUSA_ENTRE_NODOS_MS = 100;
// Tope del parametro `reintentos`: si un nodo no contesta dentro del
// timeout se le vuelve a pedir el dato hasta `reintentos` veces (con la
// misma pausa entre pedidos) antes de darlo por SIN_RESPUESTA y pasar al
// siguiente. 10 reintentos = hasta 11 pedidos por nodo.
const uint8_t  MAX_REINTENTOS       = 10;

inline bool parametrosIguales(const ParametrosRed& a, const ParametrosRed& b) {
  return a.periodo_s == b.periodo_s && a.estabilizacion_s == b.estabilizacion_s &&
         a.timeout_ms == b.timeout_ms && a.publicar == b.publicar &&
         a.reintentos == b.reintentos && a.pausa_reintento_ms == b.pausa_reintento_ms;
}

// nullptr si son validos; si no, el motivo.
inline const char* validarParametros(const ParametrosRed& p) {
  if (p.periodo_s < PERIODO_MIN_S || p.periodo_s > PERIODO_MAX_S)
    return "periodo_s fuera de rango (60 a 3600)";
  if (p.estabilizacion_s < ESTAB_MIN_S || p.estabilizacion_s > ESTAB_MAX_S)
    return "estabilizacion_s fuera de rango (15 a 60)";
  if (p.timeout_ms < TIMEOUT_MIN_MS || p.timeout_ms > TIMEOUT_MAX_MS)
    return "timeout_ms fuera de rango (500 a 5000)";
  if (p.reintentos > MAX_REINTENTOS)
    return "reintentos fuera de rango (0 a 10)";
  if (p.pausa_reintento_ms < PAUSA_REINTENTO_MIN_MS || p.pausa_reintento_ms > PAUSA_REINTENTO_MAX_MS)
    return "pausa_reintento_ms fuera de rango (100 a 30000)";
  return nullptr;
}

inline const char* validarNodos(const uint8_t* nodos, unsigned n) {
  if (n > MAX_NODOS) return "mas de 32 nodos";
  for (unsigned i = 0; i < n; i++) {
    if (nodos[i] < 1 || nodos[i] > 254) return "direccion fuera de rango (1 a 254)";
    for (unsigned j = 0; j < i; j++)
      if (nodos[i] == nodos[j]) return "direccion repetida";
  }
  return nullptr;
}

// Lo que tarda una ronda en el peor caso: todos los nodos agotan el timeout
// en todos sus reintentos.
inline uint32_t duracionMaximaRonda_ms(const ParametrosRed& p, unsigned n) {
  return (uint32_t)(N_COPIAS_MEDIR - 1) * ventanaAck_ms(n) +
         (uint32_t)p.estabilizacion_s * 1000UL + MARGEN_MEDICION_MS +
         (uint32_t)n * ((1UL + p.reintentos) * (uint32_t)p.timeout_ms +
                        (uint32_t)p.reintentos * p.pausa_reintento_ms + PAUSA_ENTRE_NODOS_MS);
}

enum Accion    : uint8_t { NADA, DIFUNDIR_MEDIR, PEDIR_DATO, NODO_NO_CONTESTO, NODO_SIN_RESPUESTA,
                           RONDA_TERMINADA };
enum Desenlace : uint8_t { PENDIENTE, FRESCA, VIEJA, SIN_RESPUESTA };
enum Recepcion : uint8_t { IGNORADA, ACEPTADA_FRESCA, ACEPTADA_VIEJA };
enum RecepcionAck : uint8_t { ACK_IGNORADO, ACK_NUEVO, ACK_REPETIDO };

class Planificador {
 public:
  Planificador()
      : estado_(ESPERA), ronda_(RONDA_NINGUNA), n_(0), idx_(0), reintentos_(0), pendiente_(false),
        n_pend_(0), perdido_(0), proxInicio_(0), inicioRonda_(0), duracion_(0), excedida_(false),
        huboRonda_(false) {
    params_ = params_pend_ = PARAMETROS_POR_DEFECTO;
  }

  // Se guarda y se aplica en el proximo tick en ESPERA: enseguida si esta
  // entre rondas, o al terminar la ronda en curso. Nunca a mitad de una.
  void configurar(const ParametrosRed& p, const uint8_t* nodos, uint8_t n) {
    if (n > MAX_NODOS) n = MAX_NODOS;
    params_pend_ = p;
    memcpy(nodos_pend_, nodos, n);
    n_pend_ = n;
    pendiente_ = true;
  }

  // `rondaInicial` conviene que sea al azar: si el gateway se reinicia, un
  // nodo no puede confundir su medicion vieja con la de la ronda nueva por
  // coincidir el numero.
  void arrancar(uint32_t ahora, uint16_t rondaInicial, uint32_t demora_ms) {
    ronda_ = rondaInicial;
    proxInicio_ = ahora + demora_ms;
    estado_ = ESPERA;
  }

  Accion tick(uint32_t ahora) {
    switch (estado_) {
      case ESPERA: {
        if (pendiente_) aplicarPendiente(ahora);
        if ((int32_t)(ahora - proxInicio_) < 0) return NADA;
        const uint32_t periodo = (uint32_t)params_.periodo_s * 1000UL;
        inicioRonda_ = ahora;
        huboRonda_ = true;
        proxInicio_ += periodo;
        // Si aun asi quedo en el pasado (ronda muy excedida o primera
        // ronda), se reancla en el presente.
        if ((int32_t)(ahora - proxInicio_) >= 0) proxInicio_ = ahora + periodo;

        ronda_ = siguienteRonda(ronda_);
        for (uint8_t i = 0; i < n_; i++) {
          desenlace_[i] = PENDIENTE; sensores_[i] = 0; reiniciado_[i] = false;
          ack_[i] = false; copiaAck_[i] = 0; latenciaAck_[i] = 0;
        }
        if (n_ == 0) { estado_ = CIERRE; return NADA; }
        copias_ = 1;
        tCopia_ = ahora;
        armarLista();
        estado_ = MIDIENDO;
        return DIFUNDIR_MEDIR;
      }

      case MIDIENDO:
        if (copias_ < N_COPIAS_MEDIR && faltanAcks() > 0 &&
            ahora - tCopia_ >= ventanaAck_ms(nLista_)) {
          copias_++;
          tCopia_ = ahora;
          armarLista();
          return DIFUNDIR_MEDIR;
        }
        // Se espera a que se resuelva la ultima copia (todos acusaron, o ya
        // no quedan copias) y a que termine la ventana de quien la escucho.
        if (copias_ < N_COPIAS_MEDIR && faltanAcks() > 0) return NADA;
        if (ahora - tCopia_ < (uint32_t)params_.estabilizacion_s * 1000UL + MARGEN_MEDICION_MS)
          return NADA;
        idx_ = 0;
        reintentos_ = 0;
        tPedido_ = ahora;
        estado_ = PIDIENDO;
        return PEDIR_DATO;

      case PIDIENDO:
        if (ahora - tPedido_ < params_.timeout_ms) return NADA;
        if (reintentos_ < params_.reintentos) {
          // Se le vuelve a pedir al mismo nodo tras la pausa de siempre.
          reintentos_++;
          tPausa_ = ahora;
          pausa_ = params_.pausa_reintento_ms;
          estado_ = PAUSA;
          return NODO_NO_CONTESTO;
        }
        perdido_ = nodos_[idx_];
        desenlace_[idx_] = SIN_RESPUESTA;
        avanzar(ahora);
        return NODO_SIN_RESPUESTA;

      case PAUSA:
        if (ahora - tPausa_ < pausa_) return NADA;
        tPedido_ = ahora;
        estado_ = PIDIENDO;
        return PEDIR_DATO;

      case CIERRE:
        duracion_ = ahora - inicioRonda_;
        excedida_ = (int32_t)(ahora - proxInicio_) > 0;
        estado_ = ESPERA;
        return RONDA_TERMINADA;
    }
    return NADA;
  }

  // Una respuesta solo cuenta si es del nodo al que se le esta pidiendo.
  // Si trae otra ronda, el nodo no escucho la orden de medir y lo que tiene
  // es viejo: se registra, pero no se publica.
  Recepcion recibir(const Respuesta& r, uint32_t ahora) {
    // Tambien vale si llega tarde, en la pausa previa a un reintento.
    const bool esperando = estado_ == PIDIENDO || (estado_ == PAUSA && reintentos_ > 0);
    if (!esperando || r.id_nodo != nodos_[idx_]) return IGNORADA;
    Recepcion resultado;
    if (r.ronda == ronda_) {
      desenlace_[idx_] = FRESCA;
      sensores_[idx_] = r.estado;
      resultado = ACEPTADA_FRESCA;
    } else {
      // RONDA_NINGUNA: el nodo no midio nunca desde que arranco, o sea que
      // se reinicio (p. ej. por el pico de corriente al despertar el SDS011).
      if (r.ronda == RONDA_NINGUNA) reiniciado_[idx_] = true;
      desenlace_[idx_] = VIEJA;
      resultado = ACEPTADA_VIEJA;
    }
    avanzar(ahora);
    return resultado;
  }

  // ACK de MEDIR (v3). Vale solo mientras se difunde la orden y si es de
  // esta ronda y de un nodo de la lista.
  RecepcionAck recibirAck(uint8_t id, uint16_t ronda, uint32_t ahora) {
    if (estado_ != MIDIENDO || ronda != ronda_) return ACK_IGNORADO;
    for (uint8_t i = 0; i < n_; i++) {
      if (nodos_[i] != id) continue;
      if (ack_[i]) return ACK_REPETIDO;
      ack_[i] = true;
      copiaAck_[i] = copias_;
      latenciaAck_[i] = ahora - tCopia_;
      return ACK_NUEVO;
    }
    return ACK_IGNORADO;
  }

  // La lista que va en la copia de MEDIR que se acaba de pedir (los que
  // todavia no acusaron, en el orden de la configuracion).
  uint8_t listaMedir(const uint8_t** lista) const { *lista = lista_; return nLista_; }
  bool ackMedir(uint8_t i) const { return ack_[i]; }
  uint8_t copiaAck(uint8_t i) const { return copiaAck_[i]; }        // 1..4; 0 = sin ACK
  uint32_t latenciaAck(uint8_t i) const { return latenciaAck_[i]; } // desde su copia
  uint8_t faltanAcks() const {
    uint8_t f = 0;
    for (uint8_t i = 0; i < n_; i++) if (!ack_[i]) f++;
    return f;
  }

  uint16_t ronda() const { return ronda_; }
  uint8_t nodoActual() const { return nodos_[idx_]; }
  uint8_t nodoPerdido() const { return perdido_; }   // tras NODO_SIN_RESPUESTA
  // Reintentos hechos al nodo actual (0 en el primer pedido).
  uint8_t reintentos() const { return reintentos_; }
  const ParametrosRed& parametros() const { return params_; }
  uint8_t cantidadNodos() const { return n_; }
  // Entre rondas: se puede ceder el canal (p. ej. al modo debug).
  bool enEspera() const { return estado_ == ESPERA; }
  uint8_t nodo(uint8_t i) const { return nodos_[i]; }
  Desenlace desenlace(uint8_t i) const { return desenlace_[i]; }
  uint8_t sensores(uint8_t i) const { return sensores_[i]; }
  // Contesto con RONDA_NINGUNA: se reinicio desde la ronda anterior.
  bool reiniciado(uint8_t i) const { return reiniciado_[i]; }
  uint8_t copiasMedir() const { return copias_; }
  uint32_t duracionUltimaRonda() const { return duracion_; }
  bool ultimaExcedida() const { return excedida_; }

 private:
  enum Estado : uint8_t { ESPERA, MIDIENDO, PIDIENDO, PAUSA, CIERRE };

  // Solo en ESPERA. Si cambio el periodo, la proxima ronda se cuenta con el
  // nuevo desde el inicio de la ultima; si ese momento ya paso, arranca
  // ahora. Antes de la primera ronda se respeta la demora de arrancar().
  void aplicarPendiente(uint32_t ahora) {
    const bool cambioPeriodo = params_pend_.periodo_s != params_.periodo_s;
    params_ = params_pend_;
    memcpy(nodos_, nodos_pend_, n_pend_);
    n_ = n_pend_;
    pendiente_ = false;
    if (!cambioPeriodo || !huboRonda_) return;
    proxInicio_ = inicioRonda_ + (uint32_t)params_.periodo_s * 1000UL;
    if ((int32_t)(ahora - proxInicio_) >= 0) proxInicio_ = ahora;
  }

  void armarLista() {
    nLista_ = 0;
    for (uint8_t i = 0; i < n_; i++) if (!ack_[i]) lista_[nLista_++] = nodos_[i];
  }

  void avanzar(uint32_t ahora) {
    idx_++;
    reintentos_ = 0;
    if (idx_ < n_) {
      tPausa_ = ahora;
      pausa_ = PAUSA_ENTRE_NODOS_MS;
      estado_ = PAUSA;
    } else {
      estado_ = CIERRE;
    }
  }

  Estado        estado_;
  ParametrosRed params_, params_pend_;
  uint16_t      ronda_;
  uint8_t       nodos_[MAX_NODOS], nodos_pend_[MAX_NODOS];
  uint8_t       n_, idx_;
  uint8_t       reintentos_;
  bool          pendiente_;
  uint8_t       n_pend_;
  uint8_t       perdido_;
  Desenlace     desenlace_[MAX_NODOS];
  uint8_t       sensores_[MAX_NODOS];
  uint8_t       copias_ = 0;
  bool          ack_[MAX_NODOS] = {};
  uint8_t       copiaAck_[MAX_NODOS] = {};
  uint32_t      latenciaAck_[MAX_NODOS] = {};
  uint8_t       lista_[MAX_NODOS];
  uint8_t       nLista_ = 0;
  bool          reiniciado_[MAX_NODOS];
  uint32_t      proxInicio_, inicioRonda_, tCopia_ = 0, tPedido_, tPausa_;
  uint32_t      pausa_ = PAUSA_ENTRE_NODOS_MS;   // la de la PAUSA en curso
  uint32_t      duracion_;
  bool          excedida_;
  bool          huboRonda_;   // ya arranco alguna ronda (inicioRonda_ es valido)
};

#endif

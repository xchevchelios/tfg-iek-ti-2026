/*
 * Protocolo LoRa entre el gateway y los nodos — version 3.
 *
 * COPIA IDENTICA en firmware/gateway/gateway_v3/ y firmware/nodo_v3/: el IDE
 * de Arduino solo compila archivos de la carpeta del sketch.
 *
 * Ronda de medicion:
 *   1. El gateway difunde MEDIR a todos los nodos (destino 0xFF).
 *      Cada nodo despierta su SDS011, mide durante la ventana de
 *      estabilizacion, lo vuelve a dormir y guarda el resultado con el
 *      numero de ronda.
 *      v3: cada nodo acusa la orden con un ACK (AckMedir), cada uno en su
 *      turno para no chocar. El gateway repite MEDIR (hasta 4 veces) solo
 *      si le falta el ACK de alguno, y en la repeticion lista solo a esos.
 *   2. Terminada la ventana, el gateway pide el dato nodo por nodo con
 *      ENVIAR, y cada uno responde al instante con lo que tiene guardado.
 *
 * Compatibilidad: todo lo nuevo se AGREGA AL FINAL de las tramas v2, asi
 * que un equipo v2 lee la parte que conoce y descarta el resto:
 *   - MEDIR v3 = Comando (8 bytes) + cantidad + lista de direcciones. Un
 *     nodo v2 lee los 8 primeros bytes y mide igual que siempre.
 *   - Respuesta v3 = Respuesta v2 (22 bytes) + ExtensionV3 (13 bytes). Un
 *     gateway v2 (p. ej. la 2.0.4) lee los 22 primeros y publica el dato.
 *   - El ACK tiene marca propia (0x5B): un gateway v2 lo ignora.
 *   - Un nodo v2 no manda ACK: el gateway 3.0 le repite MEDIR igual que la
 *     2.x, y le pide el dato igual.
 *
 * "Byte RSSI": con el bit 7 de REG3 del E220 activado, el modulo agrega al
 * final de cada paquete recibido un byte con la intensidad de la señal
 * (dBm = -(256 - valor)). Por eso las tramas se separan por silencio
 * (receptor.h) y se reconocen por marca y largo, con o sin ese byte.
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

const uint8_t MAGIA_GATEWAY = 0xA5;
const uint8_t MAGIA_NODO    = 0x5A;
const uint8_t MAGIA_ACK     = 0x5B;   // v3: ACK de MEDIR
const uint8_t MAGIA_PRUEBA  = 0x5D;   // v3: prueba de carga (nadie la interpreta)

const uint8_t CMD_MEDIR  = 0x10;
const uint8_t CMD_ENVIAR = 0x11;

// Version del protocolo que manda un nodo v3 en su extension.
const uint8_t VERSION_PROTOCOLO = 3;

// Direcciones validas de nodo: 1..254. El 0 queda sin usar y el 255 es la
// difusion a todos.
const uint8_t DIRECCION_TODOS = 0xFF;

// Ronda 0 = "este nodo todavia no midio nunca". Las rondas reales van de 1 a
// 65535 y al dar la vuelta saltan el 0.
const uint16_t RONDA_NINGUNA = 0;

// Bits de Respuesta.estado
const uint8_t ESTADO_PM_OK = 0x01;   // el SDS011 entrego al menos una lectura
const uint8_t ESTADO_TH_OK = 0x02;   // el DHT21 entrego al menos una lectura

// Bits de AckMedir.estado
const uint8_t ACK_YA_MIDIENDO = 0x01;   // la orden es una copia: ya estaba midiendo
const uint8_t ACK_PM_OK       = 0x02;   // el SDS011 anduvo en la medicion anterior
const uint8_t ACK_TH_OK       = 0x04;   // el DHT21 anduvo en la medicion anterior

// ---- Turnos del ACK de MEDIR ----
// El nodo que esta en la posicion k (1, 2, ...) de la lista de la orden
// contesta SLOT_ACK_MS * k despues de escucharla. Sin lista (gateway v2) no
// se acusa. Una trama corta a 2,4 kbps tarda unos 150 ms en
// el aire: 400 ms deja margen entre un ACK y el siguiente.
const uint32_t SLOT_ACK_MS = 400;
// Lo que el gateway espera los ACK de una copia de MEDIR con n nodos en
// la lista: la propia orden en el aire + n turnos + el ultimo ACK en el aire.
inline uint32_t ventanaAck_ms(unsigned n) { return 300 + (uint32_t)n * SLOT_ACK_MS + 500; }

const uint8_t MAX_LISTA_MEDIR = 32;   // el mismo tope de nodos del gateway

typedef struct __attribute__((packed)) {
  uint8_t  magia;             // MAGIA_GATEWAY
  uint8_t  tipo;              // CMD_MEDIR o CMD_ENVIAR
  uint8_t  destino;           // direccion del nodo, o DIRECCION_TODOS
  uint16_t ronda;             // ronda en curso
  uint8_t  estabilizacion_s;  // MEDIR: segundos de trabajo del SDS011
  uint16_t periodo_s;         // MEDIR: cada cuanto llega la proxima orden
} Comando;                    // 8 bytes

typedef struct __attribute__((packed)) {
  uint8_t  magia;             // MAGIA_NODO
  uint8_t  id_nodo;
  uint16_t ronda;             // ronda a la que pertenece la medicion
  uint8_t  estado;            // ESTADO_PM_OK | ESTADO_TH_OK
  uint8_t  muestras_pm;       // lecturas del SDS011 que entraron al promedio
  float    pm25;
  float    pm10;
  float    temperatura;
  float    humedad;
} Respuesta;                  // 22 bytes

// v3: va pegada despues de la Respuesta, en la misma trama.
typedef struct __attribute__((packed)) {
  uint8_t  version;           // VERSION_PROTOCOLO
  uint8_t  firmware;          // version del firmware del nodo: 30 = 3.0
  int8_t   rssi_bajada;       // dBm con que el nodo escucho el pedido; 0 = sin dato
  uint16_t ultima_medir;      // ultima ronda de MEDIR que escucho
  uint8_t  motivo_reinicio;   // esp_reset_reason() del ultimo arranque
  uint16_t arranques;         // arranques desde que se cargo la v3
  uint16_t radio_reinicios;   // veces que reinicio su E220 por silencio
  uint8_t  config_e220;       // ConfigE220 (abajo)
  uint16_t encendido_min;     // minutos desde el arranque (tope 65535)
} ExtensionV3;                // 13 bytes

// Estado de la configuracion del E220 del nodo al arrancar.
enum ConfigE220 : uint8_t {
  E220_SIN_LEER = 0,          // todavia no se leyo
  E220_OK = 1,                // ya estaba bien
  E220_CORREGIDA = 2,         // estaba distinta y se corrigio
  E220_NO_RESPONDE = 3,       // no contesto en modo configuracion
  E220_NO_SE_PUDO = 4,        // se escribio pero la relectura no coincide
};

typedef struct __attribute__((packed)) {
  Respuesta   base;
  ExtensionV3 ext;
} RespuestaV3;                // 35 bytes

typedef struct __attribute__((packed)) {
  uint8_t  magia;             // MAGIA_ACK
  uint8_t  id_nodo;
  uint16_t ronda;             // la ronda de la orden que acusa
  int8_t   rssi_bajada;       // dBm con que escucho la orden; 0 = sin dato
  uint8_t  estado;            // ACK_*
} AckMedir;                   // 6 bytes

static_assert(sizeof(Comando) == 8, "Comando debe ocupar 8 bytes");
static_assert(sizeof(Respuesta) == 22, "Respuesta debe ocupar 22 bytes");
static_assert(sizeof(ExtensionV3) == 13, "ExtensionV3 debe ocupar 13 bytes");
static_assert(sizeof(RespuestaV3) == 35, "RespuestaV3 debe ocupar 35 bytes");
static_assert(sizeof(AckMedir) == 6, "AckMedir debe ocupar 6 bytes");

inline bool comandoValido(const Comando& c) {
  if (c.magia != MAGIA_GATEWAY) return false;
  if (c.tipo == CMD_MEDIR) return c.destino == DIRECCION_TODOS && c.estabilizacion_s > 0;
  if (c.tipo == CMD_ENVIAR) return c.destino >= 1 && c.destino <= 254;
  return false;
}

inline bool respuestaValida(const Respuesta& r) {
  return r.magia == MAGIA_NODO && r.id_nodo >= 1 && r.id_nodo <= 254;
}

inline bool ackValido(const AckMedir& a) {
  return a.magia == MAGIA_ACK && a.id_nodo >= 1 && a.id_nodo <= 254 && a.ronda != RONDA_NINGUNA;
}

inline uint16_t siguienteRonda(uint16_t ronda) {
  uint16_t s = ronda + 1;
  return s == RONDA_NINGUNA ? 1 : s;
}

// Byte RSSI del E220 -> dBm (entre -256 y -1).
inline int16_t rssiADbm(uint8_t v) { return -(int16_t)(256 - v); }
// Para mandarlo en un int8_t: se satura en -128; 0 queda para "sin dato".
inline int8_t rssiCorto(int16_t dbm) {
  if (dbm >= 0) return 0;
  return dbm < -128 ? (int8_t)-128 : (int8_t)dbm;
}

// ---- Reconocer una rafaga recibida ----
// `datos`/`n`: lo que entrego el E220 de un paquete. `conRssi`: si el modulo
// tiene activado el byte RSSI (entonces el ultimo byte es ese). Si no se
// sabe, se prueba de las dos formas. Ademas se tolera basura al principio:
// se busca la marca en cada posicion.

enum TipoTrama : uint8_t { TRAMA_NADA, TRAMA_COMANDO, TRAMA_RESPUESTA, TRAMA_RESPUESTA_V3, TRAMA_ACK };

struct Trama {
  TipoTrama tipo;
  int16_t   rssi_dbm;        // 0 si no vino el byte RSSI
  // Segun el tipo, vale uno de estos:
  Comando     comando;
  uint8_t     n_lista;        // MEDIR v3: cuantas direcciones trae (0 = v2)
  uint8_t     lista[MAX_LISTA_MEDIR];
  RespuestaV3 respuesta;      // TRAMA_RESPUESTA llena solo .base
  AckMedir    ack;
};

// Interpreta `largo` bytes (sin el RSSI) que empiezan en `p`.
inline bool interpretarExacto(const uint8_t* p, unsigned largo, uint8_t marca, Trama& t) {
  if (largo == 0 || p[0] != marca) return false;
  if (marca == MAGIA_GATEWAY) {
    if (largo < sizeof(Comando)) return false;
    memcpy(&t.comando, p, sizeof(Comando));
    if (!comandoValido(t.comando)) return false;
    t.n_lista = 0;
    if (largo == sizeof(Comando)) { t.tipo = TRAMA_COMANDO; return true; }
    // MEDIR v3: cantidad + lista
    if (t.comando.tipo != CMD_MEDIR) return false;
    const uint8_t n = p[sizeof(Comando)];
    if (n == 0 || n > MAX_LISTA_MEDIR || largo != sizeof(Comando) + 1u + n) return false;
    memcpy(t.lista, p + sizeof(Comando) + 1, n);
    t.n_lista = n;
    t.tipo = TRAMA_COMANDO;
    return true;
  }
  if (marca == MAGIA_NODO) {
    if (largo == sizeof(Respuesta)) {
      memset(&t.respuesta, 0, sizeof(t.respuesta));
      memcpy(&t.respuesta.base, p, sizeof(Respuesta));
      if (!respuestaValida(t.respuesta.base)) return false;
      t.tipo = TRAMA_RESPUESTA;
      return true;
    }
    if (largo == sizeof(RespuestaV3)) {
      memcpy(&t.respuesta, p, sizeof(RespuestaV3));
      if (!respuestaValida(t.respuesta.base) || t.respuesta.ext.version < VERSION_PROTOCOLO) return false;
      t.tipo = TRAMA_RESPUESTA_V3;
      return true;
    }
    return false;
  }
  if (marca == MAGIA_ACK) {
    if (largo != sizeof(AckMedir)) return false;
    memcpy(&t.ack, p, sizeof(AckMedir));
    if (!ackValido(t.ack)) return false;
    t.tipo = TRAMA_ACK;
    return true;
  }
  return false;
}

// `marcas`: las que le interesan a quien recibe (el gateway: NODO y ACK; el
// nodo: GATEWAY). `conRssi`: 1 si, 0 no, -1 no se sabe.
inline bool interpretarRafaga(const uint8_t* datos, unsigned n, int conRssi,
                              const uint8_t* marcas, unsigned nMarcas, Trama& t) {
  t.tipo = TRAMA_NADA;
  for (int intento = 0; intento < 2; intento++) {
    // Primero la forma que se espera; si no se sabe, primero con RSSI.
    bool rssi = (conRssi == 0) ? (intento == 1) : (intento == 0);
    if (rssi && n < 2) continue;
    const unsigned util = rssi ? n - 1 : n;
    for (unsigned i = 0; i < util; i++) {
      for (unsigned m = 0; m < nMarcas; m++) {
        if (interpretarExacto(datos + i, util - i, marcas[m], t)) {
          t.rssi_dbm = rssi ? rssiADbm(datos[n - 1]) : 0;
          return true;
        }
      }
    }
  }
  t.tipo = TRAMA_NADA;
  return false;
}

// ---- Texto para el monitor serie (el mismo formato en gateway y nodos) ----

// "Estacion_01"
inline void nombreEstacion(char* buf, size_t largo, uint8_t direccion) {
  snprintf(buf, largo, "Estacion_%02u", (unsigned)direccion);
}

// "<pm2.5 | pm10 | temperatura | humedad>", con "--" en lo que no midio.
inline void textoValores(char* buf, size_t largo, uint8_t estado,
                         float pm25, float pm10, float temperatura, float humedad) {
  char a[12] = "--", b[12] = "--", c[12] = "--", d[12] = "--";
  if (estado & ESTADO_PM_OK) {
    snprintf(a, sizeof(a), "%.1f", pm25);
    snprintf(b, sizeof(b), "%.1f", pm10);
  }
  if (estado & ESTADO_TH_OK) {
    snprintf(c, sizeof(c), "%.1f", temperatura);
    snprintf(d, sizeof(d), "%.1f", humedad);
  }
  snprintf(buf, largo, "<%s | %s | %s | %s>", a, b, c, d);
}

// esp_reset_reason() en pocas palabras (mismos numeros que esp_reset_reason_t).
inline const char* textoReinicioCodigo(uint8_t r) {
  switch (r) {
    case 1:  return "encendido";
    case 2:  return "reset externo";
    case 3:  return "por software";
    case 4:  return "panic";
    case 5:  return "watchdog int";
    case 6:  return "watchdog tareas";
    case 7:  return "watchdog";
    case 8:  return "deep sleep";
    case 9:  return "brownout";
    case 10: return "sdio";
    default: return "desconocido";
  }
}

inline const char* textoConfigE220(uint8_t c) {
  switch (c) {
    case E220_OK:          return "ok";
    case E220_CORREGIDA:   return "corregida";
    case E220_NO_RESPONDE: return "no responde";
    case E220_NO_SE_PUDO:  return "no se pudo corregir";
    default:               return "sin leer";
  }
}

#endif

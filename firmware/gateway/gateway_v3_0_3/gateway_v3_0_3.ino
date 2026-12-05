/*
 * =====================================================================
 * GATEWAY 3.0 — protocolo LoRa v3 (ACK de MEDIR) + configuracion remota
 * =====================================================================
 *   Core 1: radio. Rondas de medicion segun planificador.h.
 *   Core 0: red. Wi-Fi, MQTT, configuracion remota y NVS.
 * Los nucleos solo se comunican por colas de FreeRTOS: cada uno es dueño
 * de su estado, y nunca hay dos tareas tocando el cliente MQTT o la UART.
 *
 * Configuracion remota (mensajes retenidos, el broker los entrega al
 * conectar):
 *   gateway/config/nodos       lista de direcciones (la publica la API)
 *   gateway/config/parametros  periodo, ventana, timeout, publicar (gestor)
 * Lo que el gateway efectivamente aplico lo reporta en:
 *   gateway/estado/aplicado    (retenido)
 * Desde la 3.0.2 la configuracion nueva se aplica enseguida si el gateway
 * esta entre rondas, o al terminar la ronda en curso: ya no espera a que se
 * cumpla el periodo viejo. Si cambia el periodo, la proxima ronda se cuenta
 * con el nuevo desde el inicio de la ultima (ver planificador.h).
 * Desde la 3.0.3 el E220 del gateway transmite con E220_POTENCIA (3 = 21 dBm
 * en el E220-400T30D, 10 dBm en el T22D) en vez de la maxima del modulo.
 * Una configuracion invalida se rechaza entera: el gateway sigue con la
 * que tenia y el motivo aparece en el reporte. La ultima configuracion
 * aceptada se guarda en NVS, asi que arranca con ella aunque no haya red.
 *
 * Sin red, el gateway sigue interrogando a los nodos (se ve por el monitor
 * serie) y guarda hasta 64 mediciones en memoria para publicarlas al
 * reconectar. Con rondas de 5 minutos y 2 nodos, son unas 2,5 horas.
 *
 * Wi-Fi: se elige en secretos.h con WIFI_USAR_EAP. En 1, red institucional
 * WPA2-Enterprise (PEAP) con el correo y la contraseña de la cuenta; en 0,
 * red comun con SSID y clave. La reconexion no bloquea la tarea de red:
 *   - Wi-Fi: rafagas de hasta 8 intentos separados 2 s, uno a la vez (el
 *     autoReconnect del core queda apagado para que no se pisen). Si la
 *     rafaga entera falla: pausa de 30 s -> 5 min, reinicio de la radio,
 *     nuevo escaneo y otra rafaga. Se conecta al AP de mejor señal del SSID.
 *   - MAC aleatoria (administrada localmente) al arrancar, y una nueva cada
 *     vez que falla una rafaga entera: el AP la ve como otro equipo.
 *   - MQTT: reintento con espera creciente, 5 s -> 1 min. Tras 6 fallos
 *     seguidos con Wi-Fi conectado se fuerza una reconexion Wi-Fi (asociado
 *     al AP pero sin salida a internet).
 *   - Con 30 min seguidos sin broker se reinicia el ESP32. Las mediciones
 *     en la cola se pierden; la configuracion sigue en NVS.
 * Diagnostico por el monitor serie (prefijo [WIFI]): escaneo del SSID con
 * RSSI y seguridad de cada AP, cada evento (asociado, IP, desconexion con
 * su motivo explicado), estado cada 5 s mientras espera, y prueba de DNS
 * del broker al obtener IP.
 *
 * Actualizacion remota (OTA) por MQTT + HTTPS:
 *   gateway/ota          pedido (NO retenido):
 *                        {"version":"2.3.0","url":"https://.../gateway.bin","md5":"<32 hex>"}
 *   gateway/estado/ota   resultado (retenido): version en uso y como termino
 *                        el ultimo pedido.
 * El gateway corta MQTT, descarga el .bin, verifica el MD5, lo graba en la
 * otra particion OTA y se reinicia. Si algo falla sigue con el firmware que
 * tenia y lo informa en gateway/estado/ota. La radio LoRa sigue haciendo
 * rondas durante la descarga. Requiere un esquema de particiones con OTA
 * (Tools > Partition Scheme, p. ej. "Minimal SPIFFS (1.9MB APP with OTA)").
 *
 * Radio LoRa (3.0): protocolo v3, compatible con nodos v2 (ver protocolo.h).
 *   - Al arrancar se lee la configuracion del E220 y se le activa el "byte
 *     RSSI" de forma TEMPORAL (comando C2: no se graba, no gasta la
 *     memoria del modulo). Asi se sabe con que señal llego cada respuesta.
 *     Desde la 3.0.3 tambien se fija la potencia (E220_POTENCIA), igual de
 *     temporal. Nada mas se toca: canal, direccion y velocidad quedan.
 *   - Las tramas se separan por silencio (receptor.h) y se reconocen por
 *     marca y largo, con o sin el byte RSSI.
 *   - Orden de medir: los nodos v3 la acusan (ACK), cada uno en su turno.
 *     Si falta el ACK de alguno se repite, solo para los que faltan, hasta
 *     4 veces. Un nodo v2 no acusa: recibe las 4 copias como en la 2.x.
 *     Un nodo que ya la escucho ignora las copias siguientes (no mide de
 *     mas). Si un nodo contesta sin ninguna medicion (RONDA_NINGUNA) se
 *     reinicio: el reporte lo lista en ultima_ronda.reiniciados.
 * En gateway/estado/aplicado, ultima_ronda suma:
 *   medir_ack     estaciones que acusaron la orden de medir
 *   copias_medir  cuantas veces hubo que difundirla
 *   rssi          {"1": -88, ...} dBm con que llego cada respuesta
 * y "estaciones" trae lo ultimo que informo cada nodo v3: firmware, RSSI
 * con que escucho al gateway, ultima orden de medir escuchada, motivo del
 * ultimo reinicio, arranques, reinicios de su radio y estado de su E220.
 *
 * Protecciones contra brownout (2.9.1), iguales a la 2.0.4:
 *   - Wi-Fi a -1 dBm desde la 3.0.1 (el router esta a 1 cm): menos pico de consumo.
 *   - Si pasan RONDAS_MUDAS_PARA_REINICIAR rondas seguidas sin ninguna
 *     respuesta, se reinicia el E220 (modo configuracion y vuelta a
 *     normal). Se cuenta en diag.radio_reinicios.
 *
 * Monitor serie remoto (2.9.0): todo lo que se imprime sale ademas por
 * MQTT en gateway/log (no retenido), una linea por mensaje; se ve en el
 * panel, pestania Trafico MQTT. Lo del arranque se guarda y se manda al
 * conectar (ver consola.h).
 *
 * Diagnostico (2.8.1), en gateway/estado/aplicado bajo "diag":
 *   reinicio        motivo del ultimo reinicio del ESP32 (brownout = la
 *                   alimentacion cayo, p. ej. en un pico de transmision)
 *   arranques       cuantas veces arranco desde que se cargo la 2.8.1
 *   lora            si el E220 contesto al leerle la configuracion al
 *                   arrancar (SOLO lectura, no se le escribe nada) y sus
 *                   registros: direccion, canal, velocidad en el aire
 *   bytes_rx        bytes que llegaron por la radio desde el arranque
 *   tramas_validas  respuestas validas de nodos desde el arranque
 *
 * Debug LoRa (gateway/debug/config, NO retenido):
 *   {"activo":true,"nodo":2,"periodo_ms":5000,"timeout_ms":4000,"duracion_s":600}
 *   {"activo":false}  -> lo detiene
 * Como el sketch de prueba "pedir dato por LoRa": cada periodo_ms le pide
 * el dato al nodo y espera hasta timeout_ms. Cada pedido se publica en
 * gateway/debug/log (respondio o no, latencia, tasa, bytes crudos si
 * llego algo invalido) y el estado, retenido, en gateway/debug/estado. Las
 * rondas normales se pausan mientras dura (espera a que termine la ronda en
 * curso) y se reanudan solas al terminar. Termina solo pasado duracion_s.
 *
 * OTA local (ArduinoOTA): con la PC en la misma red Wi-Fi que el gateway,
 * el IDE de Arduino lo muestra en Tools > Port como "tfg-gateway" y se
 * sube el sketch como por USB. Pide la clave OTA_CLAVE de secretos.h.
 *
 * Librerias: PubSubClient (Nick O'Leary), ArduinoJson (Benoit Blanchon).
 * Credenciales: copiar secretos.example.h como secretos.h y completarlo.
 * =====================================================================
 */
#include <WiFi.h>
#include <esp_wifi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include <HTTPClient.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include <esp_system.h>

#if __has_include("secretos.h")
#include "secretos.h"
#else
#error "Falta secretos.h: copiar secretos.example.h como secretos.h y completarlo."
#endif

// Modo Wi-Fi, elegido en secretos.h:
//   WIFI_USAR_EAP 1 -> WPA2-Enterprise (PEAP) con EAP_SSID + correo y contraseña
//   WIFI_USAR_EAP 0 -> red comun WPA2-PSK con PSK_SSID + PSK_CLAVE
#ifndef WIFI_USAR_EAP
#error "secretos.h: falta WIFI_USAR_EAP (1 = WPA2-Enterprise, 0 = SSID + clave)."
#endif
#if WIFI_USAR_EAP
  #if !defined(EAP_SSID) || !defined(EAP_ANONIMO) || !defined(EAP_IDENTIDAD) || !defined(EAP_CLAVE)
  #error "secretos.h: con WIFI_USAR_EAP 1 hacen falta EAP_SSID, EAP_ANONIMO, EAP_IDENTIDAD y EAP_CLAVE."
  #endif
  #define WIFI_SSID EAP_SSID
#else
  #if !defined(PSK_SSID) || !defined(PSK_CLAVE)
  #error "secretos.h: con WIFI_USAR_EAP 0 hacen falta PSK_SSID y PSK_CLAVE."
  #endif
  #define WIFI_SSID PSK_SSID
#endif

#ifndef OTA_CLAVE
#error "secretos.h: falta OTA_CLAVE (clave para subir firmware por Wi-Fi desde el IDE)."
#endif

#include "protocolo.h"
#include "receptor.h"
#include "consola.h"
#include "planificador.h"
#include "depuracion.h"

#define FIRMWARE_VERSION "3.0.3"

// ---- MODO DEBUG LoRa ----
// 1 = rondas rapidas para ver el enlace por el monitor serie. Ignora los
// limites normales (periodo >= 60 s, ventana >= 15 s), no lee ni guarda
// parametros en NVS y rechaza los que lleguen por MQTT (el rechazo se ve en
// gateway/estado/aplicado). La lista de nodos remota se sigue aplicando.
// 0 = funcionamiento normal. Volver a 0 antes de dejar el gateway instalado.
#define DEBUG_LORA             0
#define DEBUG_PERIODO_S        5      // una ronda cada 5 s
#define DEBUG_ESTABILIZACION_S 1      // el SDS011 mide 1 s: alcanza para probar el enlace
#define DEBUG_TIMEOUT_MS       500
#define DEBUG_PUBLICAR         false  // true = tambien publica a MQTT (1 dato cada 5 s por nodo)

// 1 = el gateway hace todo igual pero NO transmite por LoRa (no escribe en
// el E22). Sirve para ver si las transmisiones del E22 (1 W, ~650 mA)
// tiran el Wi-Fi. Los nodos van a figurar como "no respondio".
#define DEBUG_SIN_TX_LORA      0

// 1 = se conecta al Wi-Fi pero NO al broker MQTT (ni TLS). Con el E22
// transmitiendo, separa si lo que tira el Wi-Fi es la radio LoRa o la
// conexion MQTT/TLS del ESP32. Cada 10 s informa cuanto lleva conectado.
#define DEBUG_SIN_MQTT         0

// 1 = se conecta al broker pero hace SOLO lo mismo que el script de la
// notebook (prueba_mqtt_larga.ps1): keepalive 30 s, sin Last Will, sin
// suscribirse y sin publicar nada. Si asi no se cae, el problema esta en
// lo que el gateway publica/suscribe; si se cae igual, la red trata
// distinto al ESP32 en el puerto 8883.
#define DEBUG_MQTT_MINIMO      0

// 1 = en vez de MQTT, mantiene una conexion HTTPS (TLS al 443) abierta con
// DEBUG_TLS_HOST y le pide "HEAD /" cada 10 s. Si asi no se cae, la red
// deja al ESP32 usar el 443 y la solucion es llevar MQTT a ese puerto.
#define DEBUG_TLS_443          0
#define DEBUG_TLS_HOST         "www.google.com"

#define RXD2    16
#define TXD2    17
#define PIN_M0  19
#define PIN_M1  18
#define LED_PIN 2

const char*    MQTT_HOST      = "mqtt.aire-campus-una.org";
const uint16_t MQTT_PUERTO    = 8883;
const char*    MQTT_CLIENT_ID = "tfg_gateway";

const char* TOPIC_ESTADO            = "estaciones/estado";   // Last Will
const char* TOPIC_CONFIG_NODOS      = "gateway/config/nodos";
const char* TOPIC_CONFIG_PARAMETROS = "gateway/config/parametros";
const char* TOPIC_APLICADO          = "gateway/estado/aplicado";
const char* TOPIC_OTA               = "gateway/ota";
const char* TOPIC_ESTADO_OTA        = "gateway/estado/ota";
const char* TOPIC_LOG               = "gateway/log";
const char* TOPIC_DEBUG_CONFIG      = "gateway/debug/config";
const char* TOPIC_DEBUG_LOG         = "gateway/debug/log";
const char* TOPIC_DEBUG_ESTADO      = "gateway/debug/estado";

// Solo se aceptan URLs que empiecen asi. Conviene ponerla mas estricta,
// p. ej. "https://github.com/<usuario>/<repo>/releases/download/".
#define OTA_PREFIJO_URL "https://"
const uint32_t OTA_INACTIVIDAD_MS = 20000;   // sin bytes nuevos: se aborta
const char*    OTA_NOMBRE         = "tfg-gateway";   // como aparece en el IDE

// Lista con la que arranca un gateway recien flasheado, antes de recibir
// su primera configuracion. Desde entonces manda la que guardo en NVS.
const uint8_t NODOS_INICIALES[] = {1, 2};

// Cualquier hora anterior a 2024 significa que el NTP todavia no sincronizo.
const time_t EPOCH_MINIMO = 1704067200;

const unsigned LARGO_COLA_MEDICIONES = 64;

struct ConfigRed {
  ParametrosRed params;
  uint8_t n;
  uint8_t nodos[MAX_NODOS];
};

// La medicion guarda su instante en millis() y no en hora UTC: el gateway
// puede medir antes de que el NTP sincronice (la primera ronda arranca a los
// 3 s del encendido) o durante un corte de red. La hora UTC se calcula
// recien al publicar, restando la antiguedad de la medicion a la hora actual.
struct Medicion {
  uint8_t  id_nodo;
  uint8_t  estado;
  uint32_t marca_ms;
  float    pm25, pm10, temperatura, humedad;
};

// Lo ultimo que informo un nodo v3 en la extension de su respuesta.
struct InfoEstacion {
  bool     valida;                // ya contesto alguna vez con protocolo v3
  uint8_t  firmware;              // 30 = 3.0
  int8_t   rssi_bajada;
  uint16_t ultima_medir;
  uint8_t  motivo_reinicio;
  uint16_t arranques;
  uint16_t radio_reinicios;
  uint8_t  config_e220;
  uint16_t encendido_min;
};

struct Resumen {
  ConfigRed config;              // la que se uso en esta ronda
  uint16_t  ronda;
  uint32_t  duracion_ms;
  bool      excedida;
  uint8_t   desenlaces[MAX_NODOS];
  uint8_t   sensores[MAX_NODOS];
  bool      reiniciados[MAX_NODOS]; // contesto sin ninguna medicion
  uint32_t  descartadas;
  // v3
  uint8_t   copias_medir;
  bool      ack[MAX_NODOS];          // acuso la orden de medir
  uint16_t  latencia_ack[MAX_NODOS]; // ms desde la copia que acuso
  int16_t   rssi[MAX_NODOS];         // dBm de su respuesta; 0 = sin dato
  InfoEstacion info[MAX_NODOS];
};

WiFiClientSecure clienteTLS;
PubSubClient mqtt(clienteTLS);
Preferences nvs;

QueueHandle_t colaMediciones;   // core 1 -> core 0
QueueHandle_t buzonConfig;      // core 0 -> core 1; un lugar, gana la ultima
QueueHandle_t buzonResumen;     // core 1 -> core 0; un lugar, gana la ultima
QueueHandle_t buzonDebug;       // core 0 -> core 1; pedido de debug, gana el ultimo
QueueHandle_t colaEventosDebug; // core 1 -> core 0; lo que se publica en el log

// ---- Debug LoRa ----
enum TipoEventoDebug : uint8_t { EV_ESPERANDO_RONDA, EV_INICIO, EV_RESPUESTA, EV_SIN_RESPUESTA,
                                 EV_OTRO_NODO, EV_FIN };
struct EventoDebug {
  TipoEventoDebug tipo;
  ConfigDebug cfg;
  uint32_t pedido, respuestas, latencia_ms, restante_ms;
  uint8_t  nodo;            // el que contesto (EV_OTRO_NODO: uno que no se pidio)
  MotivoFin motivo;
  uint8_t  nCrudo;          // bytes que llegaron sin formar una respuesta valida
  uint8_t  crudo[32];
};
const uint8_t LARGO_COLA_DEBUG = 16;
Depurador depurador;              // core 1
bool debugPendiente = false;      // core 1: pedido, esperando que termine la ronda
ConfigDebug cfgDebugPendiente;    // core 1
uint8_t crudoDebug[32];           // core 1: bytes del pedido en curso
uint8_t nCrudoDebug = 0;
// Espejo en el core 0 para publicar el estado retenido.
bool dbgActivo = false, dbgEsperando = false;
ConfigDebug dbgCfg = DEBUG_POR_DEFECTO;
uint32_t dbgPedidos = 0, dbgRespuestas = 0, dbgRestanteMs = 0;
const char* dbgMotivoFin = nullptr;
const char* dbgRechazo = nullptr;

volatile bool redOk = false;          // lo escribe core 0, lo lee el LED
volatile bool rondaSinDatos = false;  // lo escribe core 1, lo lee el LED

// ---- Protecciones (2.9.1) ----
// El router esta a 1 cm (RSSI -11 dBm con 2 dBm): -1 dBm, el minimo del
// ESP32, sobra y baja el pico de consumo del Wi-Fi.
const wifi_power_t WIFI_POTENCIA = WIFI_POWER_MINUS_1dBm;
const uint8_t RONDAS_MUDAS_PARA_REINICIAR = 3;
uint8_t rondasMudas = 0;                    // core 1
volatile uint32_t reiniciosRadio = 0;       // core 1 escribe, core 0 reporta

// ---- Estado del core 0 (red) ----
ConfigRed   configDeseada;            // la ultima aceptada; es la de NVS
const char* rechazoNodos = nullptr;
const char* rechazoParametros = nullptr;
Resumen     ultimoResumen;
bool        hayResumen = false;

// ---- Estado del core 1 (radio) ----
Consola Log;   // como Serial, pero ademas va a gateway/log (consola.h)

Planificador planificador;
Receptor receptor;
// Si el E220 del gateway tiene activo el byte RSSI: 1 si, 0 no, -1 no se sabe.
int rssiLora = -1;
// Por nodo, en el orden de la configuracion de la ronda en curso.
int16_t rssiRonda[MAX_NODOS];
// Por direccion (1..254): lo ultimo que informo cada nodo v3.
InfoEstacion infoEstacion[255];

// ---- Diagnostico (2.8.1) ----
const char* motivoReinicio = "?";
uint32_t arranques = 0;
bool     loraResponde = false;     // el E220 contesto la lectura de configuracion
uint8_t  loraRegs[6] = {0};        // ADDH ADDL REG0 REG1 REG2(canal) REG3
volatile uint32_t bytesRxLora = 0;      // core 1
volatile uint32_t tramasValidasLora = 0;
uint16_t rondaMarcada = RONDA_NINGUNA;
uint32_t marcaRondaMs = 0;
uint32_t descartadas = 0;

// =====================================================================
// NVS
// =====================================================================
// Preferences no guarda bloques vacios, por eso la cantidad de nodos va
// aparte: una lista vacia (todas las estaciones de baja) es valida.
void cargarConfig(ConfigRed& c) {
  c.params = PARAMETROS_POR_DEFECTO;
  c.n = sizeof(NODOS_INICIALES);
  memcpy(c.nodos, NODOS_INICIALES, c.n);

  nvs.begin("gateway", true);
  // Una clave por version de la estructura ("params3" desde que existe
  // `pausa_reintento_ms`, "params2" con `reintentos`, "params" antes): las
  // viejas pueden medir lo mismo por el relleno, asi que se distinguen por
  // la clave y no por el largo. Lo que falta toma el valor por defecto.
  if (nvs.getBytesLength("params3") == sizeof(ParametrosRed)) {
    ParametrosRed p;
    nvs.getBytes("params3", &p, sizeof(p));
    if (!validarParametros(p)) c.params = p;
  } else if (nvs.getBytesLength("params2") == sizeof(ParametrosRedV2)) {
    ParametrosRedV2 v;
    nvs.getBytes("params2", &v, sizeof(v));
    ParametrosRed p = {v.periodo_s, v.estabilizacion_s, v.timeout_ms, v.publicar, v.reintentos,
                       PARAMETROS_POR_DEFECTO.pausa_reintento_ms};
    if (!validarParametros(p)) c.params = p;
  } else if (nvs.getBytesLength("params") == sizeof(ParametrosRedV1)) {
    // Guardado por un firmware anterior a `reintentos`: se conserva el resto.
    ParametrosRedV1 v;
    nvs.getBytes("params", &v, sizeof(v));
    ParametrosRed p = {v.periodo_s, v.estabilizacion_s, v.timeout_ms, v.publicar,
                       PARAMETROS_POR_DEFECTO.reintentos, PARAMETROS_POR_DEFECTO.pausa_reintento_ms};
    if (!validarParametros(p)) c.params = p;
  }
  if (nvs.isKey("n_nodos")) {
    uint8_t n = nvs.getUChar("n_nodos", 0);
    uint8_t tmp[MAX_NODOS];
    if (n == 0) {
      c.n = 0;
    } else if (n <= MAX_NODOS && nvs.getBytes("nodos", tmp, n) == n && !validarNodos(tmp, n)) {
      memcpy(c.nodos, tmp, n);
      c.n = n;
    }
  }
  nvs.end();
}

void guardarNodos(const ConfigRed& c) {
  nvs.begin("gateway", false);
  nvs.putUChar("n_nodos", c.n);
  if (c.n > 0) nvs.putBytes("nodos", c.nodos, c.n);
  nvs.end();
}

void guardarParametros(const ConfigRed& c) {
  nvs.begin("gateway", false);
  nvs.putBytes("params3", &c.params, sizeof(c.params));
  nvs.end();
}

// =====================================================================
// RED (core 0)
// =====================================================================
double redondear(float x) { return round(x * 10.0) / 10.0; }

void publicarAplicado() {
#if DEBUG_MQTT_MINIMO
  return;   // modo minimo: no se publica nada
#endif
  if (!hayResumen || !mqtt.connected()) return;
  const Resumen& r = ultimoResumen;

  JsonDocument doc;
  doc["firmware"] = FIRMWARE_VERSION;
  doc["ronda"] = r.ronda;
  JsonArray nodos = doc["nodos"].to<JsonArray>();
  for (uint8_t i = 0; i < r.config.n; i++) nodos.add(r.config.nodos[i]);
  doc["periodo_s"] = r.config.params.periodo_s;
  doc["estabilizacion_s"] = r.config.params.estabilizacion_s;
  doc["timeout_ms"] = r.config.params.timeout_ms;
  doc["publicar"] = r.config.params.publicar;
  doc["reintentos"] = r.config.params.reintentos;
  doc["pausa_reintento_ms"] = r.config.params.pausa_reintento_ms;

  JsonObject ultima = doc["ultima_ronda"].to<JsonObject>();
  ultima["duracion_ms"] = r.duracion_ms;
  ultima["excedida"] = r.excedida;
  JsonArray frescas = ultima["frescas"].to<JsonArray>();
  JsonArray viejas = ultima["viejas"].to<JsonArray>();
  JsonArray sinRespuesta = ultima["sin_respuesta"].to<JsonArray>();
  JsonArray sensorFallando = ultima["sensor_fallando"].to<JsonArray>();
  for (uint8_t i = 0; i < r.config.n; i++) {
    uint8_t d = r.config.nodos[i];
    if (r.desenlaces[i] == FRESCA) {
      frescas.add(d);
      if ((r.sensores[i] & (ESTADO_PM_OK | ESTADO_TH_OK)) != (ESTADO_PM_OK | ESTADO_TH_OK))
        sensorFallando.add(d);
    } else if (r.desenlaces[i] == VIEJA) {
      viejas.add(d);
    } else if (r.desenlaces[i] == SIN_RESPUESTA) {
      sinRespuesta.add(d);
    }
  }

  // Nodos que contestaron sin ninguna medicion: se reiniciaron.
  JsonArray reiniciados = ultima["reiniciados"].to<JsonArray>();
  for (uint8_t i = 0; i < r.config.n; i++)
    if (r.reiniciados[i]) reiniciados.add(r.config.nodos[i]);

  // v3: quien acuso la orden de medir, y con que señal llego cada respuesta.
  ultima["copias_medir"] = r.copias_medir;
  JsonArray medirAck = ultima["medir_ack"].to<JsonArray>();
  JsonObject latAck = ultima["latencia_ack_ms"].to<JsonObject>();
  JsonObject rssi = ultima["rssi"].to<JsonObject>();
  for (uint8_t i = 0; i < r.config.n; i++) {
    char clave[4];
    snprintf(clave, sizeof(clave), "%u", (unsigned)r.config.nodos[i]);
    if (r.ack[i]) {
      medirAck.add(r.config.nodos[i]);
      latAck[clave] = r.latencia_ack[i];
    }
    if (r.rssi[i]) rssi[clave] = r.rssi[i];
  }

  JsonObject estaciones = doc["estaciones"].to<JsonObject>();
  for (uint8_t i = 0; i < r.config.n; i++) {
    const InfoEstacion& e = r.info[i];
    if (!e.valida) continue;
    char clave[4];
    snprintf(clave, sizeof(clave), "%u", (unsigned)r.config.nodos[i]);
    JsonObject o = estaciones[clave].to<JsonObject>();
    char ver[8];
    snprintf(ver, sizeof(ver), "%u.%u", e.firmware / 10, e.firmware % 10);
    o["firmware"] = ver;
    if (e.rssi_bajada) o["rssi_bajada"] = e.rssi_bajada;
    o["ultima_medir"] = e.ultima_medir;
    o["reinicio"] = textoReinicioCodigo(e.motivo_reinicio);
    o["arranques"] = e.arranques;
    o["radio_reinicios"] = e.radio_reinicios;
    o["e220"] = textoConfigE220(e.config_e220);
    o["encendido_min"] = e.encendido_min;
  }

  JsonObject rechazos = doc["rechazos"].to<JsonObject>();
  if (rechazoNodos) rechazos["nodos"] = rechazoNodos;
  if (rechazoParametros) rechazos["parametros"] = rechazoParametros;
  doc["descartadas"] = r.descartadas;
  doc["encendido_s"] = millis() / 1000;

  JsonObject diag = doc["diag"].to<JsonObject>();
  diag["reinicio"] = motivoReinicio;
  diag["arranques"] = arranques;
  diag["bytes_rx"] = (uint32_t)bytesRxLora;
  diag["tramas_validas"] = (uint32_t)tramasValidasLora;
  diag["radio_reinicios"] = (uint32_t)reiniciosRadio;
  diag["wifi_dbm"] = -1;
  diag["rssi_lora"] = rssiLora == 1;   // byte RSSI del E220 activo
  JsonObject lora = diag["lora"].to<JsonObject>();
  lora["responde"] = loraResponde;
  if (loraResponde) {
    char hex[3 * sizeof(loraRegs)];
    size_t k = 0;
    for (uint8_t i = 0; i < sizeof(loraRegs); i++)
      k += snprintf(hex + k, sizeof(hex) - k, i ? " %02X" : "%02X", loraRegs[i]);
    lora["registros"] = hex;   // ADDH ADDL REG0 REG1 REG2 REG3
    lora["direccion"] = (loraRegs[0] << 8) | loraRegs[1];
    lora["canal"] = loraRegs[4];
    // REG0 bits 2-0: velocidad en el aire (E220: 0-2 = 2,4 kbps)
    static const char* const AIRE[] = {"2.4k", "2.4k", "2.4k", "4.8k", "9.6k", "19.2k", "38.4k", "62.5k"};
    lora["aire"] = AIRE[loraRegs[2] & 0x07];
    // REG1 bits 1-0: potencia de transmision (codigo del modulo; 0 = la maxima)
    lora["potencia"] = loraRegs[3] & 0x03;
  }

  char json[2560];
  size_t n = serializeJson(doc, json, sizeof(json));
  mqtt.publish(TOPIC_APLICADO, (const uint8_t*)json, n, true);
}

void enviarConfigAlRadio() {
  xQueueOverwrite(buzonConfig, &configDeseada);
}

void procesarNodos(JsonDocument& doc) {
  JsonArrayConst lista = doc["nodos"].as<JsonArrayConst>();
  if (lista.isNull()) { rechazoNodos = "falta la lista 'nodos'"; return; }

  uint8_t tmp[MAX_NODOS];
  unsigned n = 0;
  for (JsonVariantConst v : lista) {
    if (n >= MAX_NODOS) { rechazoNodos = "mas de 32 nodos"; return; }
    if (!v.is<int>()) { rechazoNodos = "direccion no numerica"; return; }
    int d = v.as<int>();
    if (d < 1 || d > 254) { rechazoNodos = "direccion fuera de rango (1 a 254)"; return; }
    tmp[n++] = (uint8_t)d;
  }
  const char* motivo = validarNodos(tmp, n);
  if (motivo) { rechazoNodos = motivo; return; }
  rechazoNodos = nullptr;

  // El broker reenvia el mensaje retenido en cada reconexion: si no cambio
  // nada, no se reescribe la flash.
  if (n == configDeseada.n && memcmp(tmp, configDeseada.nodos, n) == 0) return;
  configDeseada.n = n;
  memcpy(configDeseada.nodos, tmp, n);
  guardarNodos(configDeseada);
  enviarConfigAlRadio();
  Log.print("[CONFIG] Nodos:");
  for (unsigned i = 0; i < n; i++) Log.printf(" %u", (unsigned)tmp[i]);
  Log.println(n ? " (se aplica ya, o al terminar la ronda en curso)" : " ninguno");
}

// false si la clave esta pero no es un entero entre 0 y `maximo`. Si no
// esta, deja el valor que habia: se puede mandar solo lo que cambia.
bool tomarEntero(JsonVariantConst v, long maximo, long& destino) {
  if (v.isNull()) return true;
  if (!v.is<long>()) return false;
  long x = v.as<long>();
  if (x < 0 || x > maximo) return false;
  destino = x;
  return true;
}

void procesarParametros(JsonDocument& doc) {
#if DEBUG_LORA
  // El broker reenvia los parametros retenidos (60 s, 30 s...) en cada
  // conexion: en modo debug se descartan para no perder las rondas rapidas.
  (void)doc;
  rechazoParametros = "modo DEBUG_LORA: parametros fijos en el firmware";
  return;
#endif
  ParametrosRed p = configDeseada.params;
  long periodo = p.periodo_s, estab = p.estabilizacion_s, timeout = p.timeout_ms;
  long reintentos = p.reintentos;
  long pausaReintento = p.pausa_reintento_ms;

  if (!tomarEntero(doc["periodo_s"], 65535, periodo)) { rechazoParametros = "periodo_s no es un entero valido"; return; }
  if (!tomarEntero(doc["estabilizacion_s"], 255, estab)) { rechazoParametros = "estabilizacion_s no es un entero valido"; return; }
  if (!tomarEntero(doc["timeout_ms"], 65535, timeout)) { rechazoParametros = "timeout_ms no es un entero valido"; return; }
  // Si no viene (API o gestor viejos) queda el valor actual.
  if (!tomarEntero(doc["reintentos"], 255, reintentos)) { rechazoParametros = "reintentos no es un entero valido"; return; }
  if (!tomarEntero(doc["pausa_reintento_ms"], 65535, pausaReintento)) {
    rechazoParametros = "pausa_reintento_ms no es un entero valido";
    return;
  }
  if (!doc["publicar"].isNull()) {
    if (!doc["publicar"].is<bool>()) { rechazoParametros = "publicar no es true/false"; return; }
    p.publicar = doc["publicar"].as<bool>();
  }
  p.periodo_s = (uint16_t)periodo;
  p.estabilizacion_s = (uint8_t)estab;
  p.timeout_ms = (uint16_t)timeout;
  p.reintentos = (uint8_t)reintentos;
  p.pausa_reintento_ms = (uint16_t)pausaReintento;

  const char* motivo = validarParametros(p);
  if (motivo) { rechazoParametros = motivo; return; }
  rechazoParametros = nullptr;

  if (parametrosIguales(p, configDeseada.params)) return;
  configDeseada.params = p;
  guardarParametros(configDeseada);
  enviarConfigAlRadio();
  Log.printf("[CONFIG] Período %u s | ventana %u s | timeout %u ms | reintentos %u cada %u ms | "
                "publicar %s (se aplica ya, o al terminar la ronda en curso)\n",
                p.periodo_s, p.estabilizacion_s, p.timeout_ms, (unsigned)p.reintentos,
                (unsigned)(p.timeout_ms + p.pausa_reintento_ms), p.publicar ? "sí" : "no");
}

// =====================================================================
// OTA (core 0)
// =====================================================================
// El pedido llega en el callback de MQTT, pero se ejecuta despues, desde
// cicloRed(): la descarga corta la conexion MQTT y no se puede hacer
// adentro de mqtt.loop().
struct PedidoOta {
  bool pendiente;
  char version[16];
  char url[256];
  char md5[33];
};
PedidoOta pedidoOta = {false, "", "", ""};

// Como termino el ultimo pedido; se publica retenido en gateway/estado/ota.
char estadoOta[24]   = "sin_pedidos";
char detalleOta[96]  = "";
char versionPedida[16] = "";
bool estadoOtaPorPublicar = true;

void fijarEstadoOta(const char* estado, const char* detalle, const char* version) {
  snprintf(estadoOta, sizeof(estadoOta), "%s", estado);
  snprintf(detalleOta, sizeof(detalleOta), "%s", detalle ? detalle : "");
  if (version) snprintf(versionPedida, sizeof(versionPedida), "%s", version);
  estadoOtaPorPublicar = true;
  Log.printf("[OTA] %s%s%s\n", estado, detalleOta[0] ? ": " : "", detalleOta);
}

void publicarEstadoOta() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["version"] = FIRMWARE_VERSION;
  doc["estado"] = estadoOta;
  if (versionPedida[0]) doc["version_pedida"] = versionPedida;
  if (detalleOta[0]) doc["detalle"] = detalleOta;
  char json[256];
  size_t n = serializeJson(doc, json, sizeof(json));
  if (mqtt.publish(TOPIC_ESTADO_OTA, (const uint8_t*)json, n, true)) estadoOtaPorPublicar = false;
}

// Al arrancar: si antes del reinicio se grabo una actualizacion, ver si
// efectivamente arranco la version pedida.
void revisarOtaAnterior() {
  nvs.begin("gateway", false);
  String pedida = nvs.getString("ota_pedida", "");
  if (pedida.length()) nvs.remove("ota_pedida");
  nvs.end();
  if (!pedida.length()) return;
  if (pedida == FIRMWARE_VERSION) fijarEstadoOta("actualizado", nullptr, pedida.c_str());
  else fijarEstadoOta("error", "tras reiniciar arranco otra version", pedida.c_str());
}

bool esMd5(const char* s) {
  if (strlen(s) != 32) return false;
  for (int i = 0; i < 32; i++) if (!isxdigit((unsigned char)s[i])) return false;
  return true;
}

void procesarPedidoOta(const uint8_t* carga, unsigned int largo) {
  JsonDocument doc;
  if (deserializeJson(doc, carga, largo)) { fijarEstadoOta("rechazado", "JSON invalido", nullptr); return; }
  const char* version = doc["version"] | "";
  const char* url = doc["url"] | "";
  const char* md5 = doc["md5"] | "";

  if (!version[0] || strlen(version) >= sizeof(pedidoOta.version))
    { fijarEstadoOta("rechazado", "falta version (o es muy larga)", nullptr); return; }
  // Evita reinstalar la misma version si el pedido quedo retenido.
  if (strcmp(version, FIRMWARE_VERSION) == 0)
    { fijarEstadoOta("rechazado", "ya tiene esa version", version); return; }
  if (strncmp(url, OTA_PREFIJO_URL, strlen(OTA_PREFIJO_URL)) != 0 || strlen(url) >= sizeof(pedidoOta.url))
    { fijarEstadoOta("rechazado", "url no permitida (debe empezar con " OTA_PREFIJO_URL ")", version); return; }
  if (!esMd5(md5))
    { fijarEstadoOta("rechazado", "md5 invalido (32 caracteres hex)", version); return; }

  snprintf(pedidoOta.version, sizeof(pedidoOta.version), "%s", version);
  snprintf(pedidoOta.url, sizeof(pedidoOta.url), "%s", url);
  snprintf(pedidoOta.md5, sizeof(pedidoOta.md5), "%s", md5);
  for (char* c = pedidoOta.md5; *c; c++) *c = tolower(*c);
  pedidoOta.pendiente = true;
  Log.printf("[OTA] Pedido de actualizacion a v%s: %s\n", version, url);
}

// ---- OTA local desde el IDE (ArduinoOTA) ----
// Se (re)inicia cada vez que el Wi-Fi obtiene IP. Mientras se recibe el
// firmware, ArduinoOTA.handle() bloquea la tarea de red (MQTT se cae y
// el broker publica el Last Will); la radio sigue en el core 1.
bool otaLocalActiva = false;

void iniciarOtaLocal() {
  if (otaLocalActiva) ArduinoOTA.end();
  ArduinoOTA.setHostname(OTA_NOMBRE);
  ArduinoOTA.setPassword(OTA_CLAVE);
  ArduinoOTA.onStart([]() { Log.println("[OTA local] Recibiendo firmware desde el IDE..."); });
  ArduinoOTA.onProgress([](unsigned int hecho, unsigned int total) {
    static int ultimo = -10;
    int pct = total ? (int)((uint64_t)hecho * 100 / total) : 0;
    if (pct < ultimo) ultimo = -10;
    if (pct >= ultimo + 10) { ultimo = pct; Log.printf("[OTA local] %d%%\n", pct); }
  });
  ArduinoOTA.onEnd([]() { Log.println("[OTA local] Listo. Reinicio."); });
  ArduinoOTA.onError([](ota_error_t e) { Log.printf("[OTA local] Error %u\n", (unsigned)e); });
  ArduinoOTA.begin();
  otaLocalActiva = true;
  Log.printf("[OTA local] Esperando en %s.local (%s)\n", OTA_NOMBRE, WiFi.localIP().toString().c_str());
}

// ---- Debug LoRa (core 0) ----
void publicarEstadoDebug() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["activo"] = dbgActivo;
  doc["esperando_ronda"] = dbgEsperando;
  if (dbgActivo || dbgEsperando) {
    doc["nodo"] = dbgCfg.nodo;
    doc["periodo_ms"] = dbgCfg.periodo_ms;
    doc["timeout_ms"] = dbgCfg.timeout_ms;
    doc["duracion_s"] = dbgCfg.duracion_s;
  }
  if (dbgActivo) doc["restante_s"] = dbgRestanteMs / 1000;
  if (dbgPedidos) {
    doc["pedidos"] = dbgPedidos;
    doc["respuestas"] = dbgRespuestas;
  }
  if (!dbgActivo && dbgMotivoFin) doc["fin"] = dbgMotivoFin;
  if (dbgRechazo) doc["rechazo"] = dbgRechazo;
  char json[384];
  size_t n = serializeJson(doc, json, sizeof(json));
  mqtt.publish(TOPIC_DEBUG_ESTADO, (const uint8_t*)json, n, true);
}

void procesarPedidoDebug(const uint8_t* carga, unsigned int largo) {
  JsonDocument doc;
  ConfigDebug c = DEBUG_POR_DEFECTO;
  dbgRechazo = nullptr;
  if (deserializeJson(doc, carga, largo)) {
    dbgRechazo = "JSON invalido";
  } else {
    c.activo = doc["activo"] | false;
    long nodo = c.nodo, periodo = c.periodo_ms, timeout = c.timeout_ms, duracion = c.duracion_s;
    if (!tomarEntero(doc["nodo"], 255, nodo) || !tomarEntero(doc["periodo_ms"], 65535, periodo) ||
        !tomarEntero(doc["timeout_ms"], 65535, timeout) || !tomarEntero(doc["duracion_s"], 65535, duracion)) {
      dbgRechazo = "algun campo no es un entero valido";
    } else {
      c.nodo = (uint8_t)nodo;
      c.periodo_ms = (uint16_t)periodo;
      c.timeout_ms = (uint16_t)timeout;
      c.duracion_s = (uint16_t)duracion;
      dbgRechazo = validarDebug(c);
    }
  }
  if (dbgRechazo) {
    Log.printf("[DEBUG] Pedido rechazado: %s\n", dbgRechazo);
    publicarEstadoDebug();
    return;
  }
  xQueueOverwrite(buzonDebug, &c);
}

const char* textoMotivo(MotivoFin m) {
  return m == FIN_DETENIDO ? "detenido" : m == FIN_DURACION ? "duracion cumplida" : "cancelado";
}

void publicarEventoDebug(const EventoDebug& e) {
  // El estado se actualiza aunque no haya conexion: se publica al reconectar.
  switch (e.tipo) {
    case EV_ESPERANDO_RONDA:
      dbgEsperando = true; dbgActivo = false; dbgCfg = e.cfg; dbgMotivoFin = nullptr;
      dbgPedidos = dbgRespuestas = 0;
      break;
    case EV_INICIO:
      dbgEsperando = false; dbgActivo = true; dbgCfg = e.cfg; dbgMotivoFin = nullptr;
      dbgPedidos = dbgRespuestas = 0; dbgRestanteMs = e.restante_ms;
      break;
    case EV_FIN:
      dbgActivo = dbgEsperando = false; dbgMotivoFin = textoMotivo(e.motivo);
      dbgPedidos = e.pedido; dbgRespuestas = e.respuestas;
      break;
    default:
      dbgPedidos = e.pedido; dbgRespuestas = e.respuestas; dbgRestanteMs = e.restante_ms;
      break;
  }
  if (!mqtt.connected()) return;

  JsonDocument doc;
  char tasa[24];
  snprintf(tasa, sizeof(tasa), "%lu/%lu", (unsigned long)e.respuestas, (unsigned long)e.pedido);
  switch (e.tipo) {
    case EV_ESPERANDO_RONDA:
      doc["tipo"] = "esperando_ronda";
      doc["nodo"] = e.cfg.nodo;
      break;
    case EV_INICIO:
      doc["tipo"] = "inicio";
      doc["nodo"] = e.cfg.nodo;
      doc["periodo_ms"] = e.cfg.periodo_ms;
      doc["timeout_ms"] = e.cfg.timeout_ms;
      doc["duracion_s"] = e.cfg.duracion_s;
      break;
    case EV_RESPUESTA:
      doc["tipo"] = "respuesta";
      doc["pedido"] = e.pedido;
      doc["nodo"] = e.nodo;
      doc["ms"] = e.latencia_ms;
      doc["tasa"] = tasa;
      break;
    case EV_SIN_RESPUESTA:
      doc["tipo"] = "sin_respuesta";
      doc["pedido"] = e.pedido;
      doc["nodo"] = e.cfg.nodo;
      doc["timeout_ms"] = e.cfg.timeout_ms;
      doc["tasa"] = tasa;
      break;
    case EV_OTRO_NODO:
      doc["tipo"] = "otro_nodo";
      doc["nodo"] = e.nodo;
      break;
    case EV_FIN:
      doc["tipo"] = "fin";
      doc["motivo"] = textoMotivo(e.motivo);
      doc["tasa"] = tasa;
      break;
  }
  if (e.nCrudo) {
    // Llego algo que no forma una respuesta valida: ruido, una trama cortada
    // o de otro equipo. Se manda en hexadecimal, como en el sketch de prueba.
    char hex[3 * sizeof(e.crudo) + 1];
    size_t k = 0;
    for (uint8_t i = 0; i < e.nCrudo && i < sizeof(e.crudo); i++)
      k += snprintf(hex + k, sizeof(hex) - k, i ? " %02X" : "%02X", e.crudo[i]);
    doc["crudo"] = hex;
  }
  char json[384];
  size_t n = serializeJson(doc, json, sizeof(json));
  mqtt.publish(TOPIC_DEBUG_LOG, (const uint8_t*)json, n, false);
  if (e.tipo == EV_ESPERANDO_RONDA || e.tipo == EV_INICIO || e.tipo == EV_FIN ||
      e.tipo == EV_RESPUESTA || e.tipo == EV_SIN_RESPUESTA)
    publicarEstadoDebug();
}

void alRecibirMqtt(char* topic, uint8_t* carga, unsigned int largo) {
  if (largo == 0) return;   // mensaje retenido borrado: no hay nada que aplicar

  if (strcmp(topic, TOPIC_OTA) == 0) {
    procesarPedidoOta(carga, largo);
    publicarEstadoOta();
    return;
  }
  if (strcmp(topic, TOPIC_DEBUG_CONFIG) == 0) {
    procesarPedidoDebug(carga, largo);
    return;
  }

  const bool esNodos = strcmp(topic, TOPIC_CONFIG_NODOS) == 0;
  const bool esParametros = strcmp(topic, TOPIC_CONFIG_PARAMETROS) == 0;
  if (!esNodos && !esParametros) return;

  JsonDocument doc;
  if (deserializeJson(doc, carga, largo)) {
    if (esNodos) rechazoNodos = "JSON invalido";
    else rechazoParametros = "JSON invalido";
  } else if (esNodos) {
    procesarNodos(doc);
  } else {
    procesarParametros(doc);
  }

  if (esNodos && rechazoNodos) Log.printf("[CONFIG] Lista de nodos rechazada: %s\n", rechazoNodos);
  if (esParametros && rechazoParametros) Log.printf("[CONFIG] Parámetros rechazados: %s\n", rechazoParametros);
  publicarAplicado();   // para que el rechazo se vea enseguida
}

bool horaValida() { return time(nullptr) >= EPOCH_MINIMO; }

void publicarMedicion(const Medicion& m) {
  int32_t antiguedad_ms = (int32_t)(millis() - m.marca_ms);
  if (antiguedad_ms < 0) antiguedad_ms = 0;
  const time_t marca = time(nullptr) - antiguedad_ms / 1000;

  char topic[48];
  snprintf(topic, sizeof(topic), "estaciones/estacion_%02u/data", (unsigned)m.id_nodo);

  char hora[25];
  struct tm t;
  gmtime_r(&marca, &t);
  strftime(hora, sizeof(hora), "%Y-%m-%dT%H:%M:%SZ", &t);

  JsonDocument doc;
  doc["timestamp"] = hora;
  if (m.estado & ESTADO_PM_OK) {
    doc["pm25"] = redondear(m.pm25);
    doc["pm10"] = redondear(m.pm10);
  }
  if (m.estado & ESTADO_TH_OK) {
    doc["temperatura"] = redondear(m.temperatura);
    doc["humedad"] = redondear(m.humedad);
  }
  char json[256];
  size_t n = serializeJson(doc, json, sizeof(json));

  // retained = false, explicito. La version anterior llamaba
  // publish(topic, json, n): como json es char* y no uint8_t*, el
  // compilador elegia publish(topic, payload, retained) con retained = n,
  // y cada medicion quedaba retenida en el broker.
  char nombre[16];
  nombreEstacion(nombre, sizeof(nombre), m.id_nodo);
  if (mqtt.publish(topic, (const uint8_t*)json, n, false)) {
    Log.printf("[MQTT] %s publicado al broker\n", nombre);
  } else {
    Log.printf("[MQTT] %s no se pudo enviar al broker\n", nombre);
  }
}

// ---- Wi-Fi WPA2-Enterprise + reintentos ----
// Rafagas: hasta 8 intentos seguidos, separados 2 s. Si la rafaga entera
// falla, pausa larga (30 s -> 5 min) para que el AP olvide la sesion vieja
// o levante un bloqueo temporal, reinicio de radio y nuevo escaneo.
const uint8_t  WIFI_INTENTOS_RAFAGA    = 8;
const uint32_t WIFI_ESPERA_RAFAGA_MS   = 2000;
// Con MAC nueva el AP nos ve como otro equipo, asi que la primera pausa es
// corta; si sigue fallando con varias MAC, crece hasta 5 min.
const uint32_t WIFI_PAUSA_MIN_MS       = 10000;
const uint32_t WIFI_PAUSA_MAX_MS       = 300000;
const uint32_t WIFI_TIMEOUT_INTENTO_MS = 20000;   // ni conecta ni falla: cortarlo
const uint32_t MQTT_ESPERA_MIN_MS      = 5000;
const uint32_t MQTT_ESPERA_MAX_MS      = 60000;
const uint8_t  MQTT_FALLOS_FORZAR_WIFI = 6;
const uint32_t MAX_SIN_RED_MS          = 30UL * 60UL * 1000UL;

// Los escribe el manejador de eventos del core Wi-Fi; los lee core 0.
volatile bool    wifiConIP = false;
volatile uint8_t motivoDesconexion = 0;

volatile bool     intentoTerminado = true;   // el ultimo begin() ya fallo
volatile uint32_t finIntentoMs = 0;

uint32_t ultimoIntentoWiFi = 0;
uint8_t  intentosRafaga = 0;
uint16_t fallosWiFi = 0;
uint32_t pausaWiFi = WIFI_PAUSA_MIN_MS;
bool     pausaAnunciada = false;
bool     wifiEstabaArriba = false;
uint32_t conectadoDesde = 0;
uint32_t ultimoIntentoMqtt = 0;
uint32_t esperaMqtt = MQTT_ESPERA_MIN_MS;
uint8_t  fallosMqtt = 0;
uint32_t inicioSinRed = 0;     // 0 = conectado al broker
bool     ntpConfigurado = false;

// ---- Diagnostico Wi-Fi por el monitor serie ----
// Codigos de motivo de ESP-IDF (wifi_err_reason_t) mas comunes.
const char* textoMotivo(uint8_t m) {
  switch (m) {
    case 1:   return "sin especificar";
    case 2:   return "AUTH_EXPIRE: el AP no respondio a la autenticacion (señal debil?)";
    case 3:   return "AUTH_LEAVE: el AP nos saco";
    case 4:   return "ASSOC_EXPIRE: inactividad";
    case 8:   return "ASSOC_LEAVE: desconexion pedida por el ESP32";
    case 15:  return "4WAY_HANDSHAKE_TIMEOUT: fallo el intercambio de claves";
    case 23:  return "802_1X_AUTH_FAILED: RADIUS rechazo usuario/clave/metodo EAP";
    case 34:  return "MISSING_ACKS: enlace de radio malo";
    case 36:  return "STA_LEAVING: el ESP32 abandono el intento";
    case 39:  return "TIMEOUT";
    case 200: return "BEACON_TIMEOUT: se dejo de oir al AP";
    case 201: return "NO_AP_FOUND: no se encontro el SSID en este intento";
    case 202: return "AUTH_FAIL: autenticacion rechazada";
    case 203: return "ASSOC_FAIL: asociacion rechazada";
    case 204: return "HANDSHAKE_TIMEOUT: el handshake no termino a tiempo";
    case 205: return "CONNECTION_FAIL";
    case 206: return "AP_TSF_RESET: el AP se reinicio";
    case 207: return "ROAMING";
    case 208: return "ASSOC_COMEBACK_TIME_TOO_LONG: el AP (PMF) pide volver mas tarde";
    case 209: return "SA_QUERY_TIMEOUT: PMF, el AP no confirmo la sesion (deauth no verificado)";
    case 210: return "NO_AP_FOUND_W_COMPATIBLE_SECURITY";
    case 211: return "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD";
    case 212: return "NO_AP_FOUND_IN_RSSI_THRESHOLD";
    default:  return "ver wifi_err_reason_t en ESP-IDF";
  }
}

const char* textoEstado(wl_status_t s) {
  switch (s) {
    case WL_IDLE_STATUS:     return "IDLE";
    case WL_NO_SSID_AVAIL:   return "NO_SSID_AVAIL";
    case WL_SCAN_COMPLETED:  return "SCAN_COMPLETED";
    case WL_CONNECTED:       return "CONNECTED";
    case WL_CONNECT_FAILED:  return "CONNECT_FAILED";
    case WL_CONNECTION_LOST: return "CONNECTION_LOST";
    case WL_DISCONNECTED:    return "DISCONNECTED";
    default:                 return "?";
  }
}

// Numeros de wifi_auth_mode_t de ESP-IDF 5.x.
const char* textoSeguridad(wifi_auth_mode_t a) {
  switch ((int)a) {
    case 0:  return "ABIERTA (portal cautivo?)";
    case 1:  return "WEP";
    case 2:  return "WPA-PSK (clave compartida)";
    case 3:  return "WPA2-PSK (clave compartida)";
    case 4:  return "WPA/WPA2-PSK (clave compartida)";
    case 5:  return "WPA2-ENTERPRISE";
    case 6:  return "WPA3-PSK";
    case 7:  return "WPA2/WPA3-PSK";
    case 10: return "WPA3-ENTERPRISE 192 bits (PMF obligatorio)";
    case 14: return "WPA3-ENTERPRISE (PMF obligatorio)";
    case 15: return "WPA2/WPA3-ENTERPRISE mixto (PMF)";
    default: return "otra";
  }
}

// AP elegido por el ultimo escaneo: el de mejor señal entre los que emiten
// WIFI_SSID. Un SSID puede tener varios AP, y sin fijar el BSSID el ESP32
// a veces se engancha al lejano.
uint8_t mejorBssid[6];
int32_t mejorCanal = 0;
bool    hayMejorAP = false;

const char* calidadSenal(int rssi) {
  if (rssi >= -60) return "buena";
  if (rssi >= -70) return "aceptable";
  if (rssi >= -80) return "debil";
  return "MUY DEBIL";
}

// Escanea todas las redes cercanas (incluidas las ocultas), las lista de
// mayor a menor señal y marca con >>> los AP del SSID configurado.
// Bloquea 2-4 s: solo se llama al arrancar y cuando se reinicia la radio.
void escanearRed() {
  Log.println("\n[WIFI][SCAN] Escaneando todas las redes cercanas...");
  int n = WiFi.scanNetworks(false, true);
  if (n < 0) {
    Log.printf("[WIFI][SCAN] Fallo el escaneo (%d)\n", n);
    return;
  }

  // Indices ordenados por RSSI, de mayor a menor.
  const int MAX_LISTA = 64;
  int orden[MAX_LISTA];
  int total = n < MAX_LISTA ? n : MAX_LISTA;
  for (int i = 0; i < total; i++) orden[i] = i;
  for (int i = 1; i < total; i++) {
    int k = orden[i], j = i - 1;
    while (j >= 0 && WiFi.RSSI(orden[j]) < WiFi.RSSI(k)) { orden[j + 1] = orden[j]; j--; }
    orden[j + 1] = k;
  }

  Log.printf("[WIFI][SCAN] %d redes encontradas (>>> = '%s')\n", n, WIFI_SSID);
  Log.println("[WIFI][SCAN]     #  RSSI  calidad    canal  BSSID              seguridad              SSID");
  int encontrados = 0, mejorRssi = -127;
  hayMejorAP = false;
  for (int p = 0; p < total; p++) {
    int i = orden[p];
    String nombre = WiFi.SSID(i);
    bool esLaNuestra = (nombre == WIFI_SSID);
    int rssi = WiFi.RSSI(i);
    if (esLaNuestra) {
      encontrados++;
      if (rssi > mejorRssi) {
        mejorRssi = rssi;
        memcpy(mejorBssid, WiFi.BSSID(i), 6);
        mejorCanal = WiFi.channel(i);
        hayMejorAP = true;
      }
    }
    Log.printf("[WIFI][SCAN] %s %2d  %4d  %-9s  %5d  %s  %2d %-19.19s  %s\n",
                  esLaNuestra ? ">>>" : "   ", p + 1, rssi, calidadSenal(rssi),
                  WiFi.channel(i), WiFi.BSSIDstr(i).c_str(),
                  (int)WiFi.encryptionType(i), textoSeguridad(WiFi.encryptionType(i)),
                  nombre.length() ? nombre.c_str() : "(oculta)");
  }

  if (encontrados == 0) {
    Log.printf("[WIFI][SCAN] '%s' NO aparece en el escaneo.\n", WIFI_SSID);
  } else {
    Log.printf("[WIFI][SCAN] '%s': %d AP. Me fijo al mejor: "
                  "%02X:%02X:%02X:%02X:%02X:%02X canal %d, %d dBm (%s)\n",
                  WIFI_SSID, encontrados, mejorBssid[0], mejorBssid[1], mejorBssid[2],
                  mejorBssid[3], mejorBssid[4], mejorBssid[5], (int)mejorCanal,
                  mejorRssi, calidadSenal(mejorRssi));
    if (mejorRssi < -80)
      Log.println("[WIFI][SCAN] ATENCION: señal muy debil, la conexion va a fallar o cortarse.");
  }
  Log.println();
  WiFi.scanDelete();
}

void alEventoWiFi(WiFiEvent_t evento, WiFiEventInfo_t info) {
  switch (evento) {
    case ARDUINO_EVENT_WIFI_STA_START:
      Log.println("[WIFI][EV] Radio iniciada (STA_START)");
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED: {
      const uint8_t* b = info.wifi_sta_connected.bssid;
      Log.printf("[WIFI][EV] Asociado al AP %02X:%02X:%02X:%02X:%02X:%02X canal %u. "
                    "Autenticacion EAP OK, esperando IP por DHCP...\n",
                    b[0], b[1], b[2], b[3], b[4], b[5], info.wifi_sta_connected.channel);
      break;
    }
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      wifiConIP = true;
      Log.printf("[WIFI][EV] IP %s | gateway %s | DNS %s\n",
                    WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(),
                    WiFi.dnsIP().toString().c_str());
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      wifiConIP = false;
      Log.println("[WIFI][EV] Se perdio la IP (LOST_IP)");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      wifiConIP = false;
      motivoDesconexion = info.wifi_sta_disconnected.reason;
      // 8 y 36 los provoca el propio ESP32 al cortar o rehacer un intento:
      // no cuentan como el fin de un intento.
      if (motivoDesconexion != 8 && motivoDesconexion != 36) {
        intentoTerminado = true;
        finIntentoMs = millis();
      }
      Log.printf("[WIFI][EV] t=%lu ms | Desconectado, motivo %u: %s | RSSI %d\n",
                    (unsigned long)millis(), (unsigned)motivoDesconexion,
                    textoMotivo(motivoDesconexion), info.wifi_sta_disconnected.rssi);
      break;
    default:
      break;
  }
}

// Mientras no hay conexion, cada 5 s dice en que estado esta el intento.
void informarEsperaWiFi() {
  static uint32_t ultimoInforme = 0;
  if (millis() - ultimoInforme < 5000) return;
  ultimoInforme = millis();
  Log.printf("[WIFI] Esperando... estado %s, %lu s desde el ultimo intento\n",
                textoEstado(WiFi.status()),
                (unsigned long)((millis() - ultimoIntentoWiFi) / 1000));
}

// Con IP, comprueba que el DNS resuelve el broker: si no, el problema ya no
// es el Wi-Fi sino la salida a internet de la red.
void probarDnsBroker() {
  IPAddress ip;
  if (WiFi.hostByName(MQTT_HOST, ip) == 1)
    Log.printf("[WIFI] DNS OK: %s -> %s\n", MQTT_HOST, ip.toString().c_str());
  else
    Log.printf("[WIFI] DNS FALLO: no se resuelve %s (la red bloquea DNS?)\n", MQTT_HOST);
}

// ---- MAC aleatoria ----
// Se genera una al arrancar y se cambia cada vez que falla una rafaga
// entera de 8 intentos. Es "administrada localmente" (bit 1 del primer
// byte en 1) y unicast (bit 0 en 0), como las MAC privadas de los celulares.
uint8_t macActual[6];
uint16_t rotacionesMac = 0;

void generarMac() {
  esp_fill_random(macActual, sizeof(macActual));
  macActual[0] = (macActual[0] & 0xFC) | 0x02;
}

// Tiene que ir con la radio en modo STA y sin conexion en curso.
void aplicarMac() {
  esp_err_t e = esp_wifi_set_mac(WIFI_IF_STA, macActual);
  if (e == ESP_OK)
    Log.printf("[WIFI] MAC %02X:%02X:%02X:%02X:%02X:%02X (aleatoria, #%u)\n",
                  macActual[0], macActual[1], macActual[2], macActual[3], macActual[4],
                  macActual[5], (unsigned)rotacionesMac);
  else
    Log.printf("[WIFI] No se pudo cambiar la MAC (error 0x%x %s), sigue la anterior\n",
                  (unsigned)e, esp_err_to_name(e));
}

void configurarRadio() {
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POTENCIA);
  aplicarMac();
  // Los reintentos los maneja reintentarWiFi(). Con el autoReconnect del core
  // ademas, los dos se pisaban ("sta is connecting, cannot set config").
  WiFi.setAutoReconnect(false);
  WiFi.setSleep(false);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);       // ver todos los AP del SSID
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);   // y elegir el de mejor señal
}

void iniciarWiFi() {
  // Con un AP elegido en el escaneo se conecta solo a ese (BSSID + canal);
  // si el escaneo no lo encontro, deja que el ESP32 busque por SSID.
  const uint8_t* bssid = hayMejorAP ? mejorBssid : nullptr;
  int32_t canal = hayMejorAP ? mejorCanal : 0;

#if WIFI_USAR_EAP
  Log.printf("[WIFI] WiFi.begin('%s', WPA2-Enterprise PEAP, anonima='%s', usuario='%s')",
                WIFI_SSID, EAP_ANONIMO, EAP_IDENTIDAD);
#else
  Log.printf("[WIFI] WiFi.begin('%s', WPA2-PSK con clave)", WIFI_SSID);
#endif
  if (hayMejorAP)
    Log.printf(" -> AP %02X:%02X:%02X:%02X:%02X:%02X canal %d\n", bssid[0], bssid[1],
                  bssid[2], bssid[3], bssid[4], bssid[5], (int)canal);
  else
    Log.println(" -> cualquier AP");

  intentoTerminado = false;
  ultimoIntentoWiFi = millis();

#if WIFI_USAR_EAP
  // Sin certificado de CA: acepta cualquier servidor RADIUS.
  // El core 3.x agrego el parametro ttls_phase2_type antes de channel.
  #if ESP_ARDUINO_VERSION_MAJOR >= 3
  WiFi.begin(WIFI_SSID, WPA2_AUTH_PEAP, EAP_ANONIMO, EAP_IDENTIDAD, EAP_CLAVE,
             NULL, NULL, NULL, -1, canal, bssid);
  #else
  WiFi.begin(WIFI_SSID, WPA2_AUTH_PEAP, EAP_ANONIMO, EAP_IDENTIDAD, EAP_CLAVE,
             NULL, NULL, NULL, canal, bssid);
  #endif
#else
  WiFi.begin(WIFI_SSID, PSK_CLAVE, canal, bssid);
#endif
  WiFi.setTxPower(WIFI_POTENCIA);
}

void reintentarWiFi() {
  // Un solo intento a la vez: esperar a que el anterior termine.
  if (!intentoTerminado) {
    if (millis() - ultimoIntentoWiFi < WIFI_TIMEOUT_INTENTO_MS) return;
    Log.println("[WIFI] El intento no termino en 20 s: lo corto.");
    WiFi.disconnect();
    intentoTerminado = true;
    finIntentoMs = millis();
  }

  const bool enPausa = intentosRafaga >= WIFI_INTENTOS_RAFAGA;
  if (enPausa && !pausaAnunciada) {
    pausaAnunciada = true;
    Log.printf("\n[WIFI] %u intentos seguidos fallaron. Pausa de %lu s, "
                  "despues MAC nueva.\n",
                  (unsigned)WIFI_INTENTOS_RAFAGA, (unsigned long)(pausaWiFi / 1000));
  }
  if (millis() - finIntentoMs < (enPausa ? pausaWiFi : WIFI_ESPERA_RAFAGA_MS)) return;

  if (enPausa) {
    intentosRafaga = 0;
    pausaAnunciada = false;
    pausaWiFi = min(pausaWiFi * 2, WIFI_PAUSA_MAX_MS);
    Log.println("[WIFI] Fin de la pausa: MAC nueva, reinicio la radio y vuelvo a escanear.");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    vTaskDelay(500 / portTICK_PERIOD_MS);
    generarMac();
    rotacionesMac++;
    configurarRadio();   // aplica la MAC nueva
    escanearRed();
  }

  // Por si el driver quedo a mitad de un intento ("sta is connecting,
  // cannot set config"): el evento que genera (motivo 8) no cuenta como fallo.
  WiFi.disconnect();
  vTaskDelay(100 / portTICK_PERIOD_MS);

  intentosRafaga++;
  fallosWiFi++;
  Log.printf("[WIFI] Intento %u/%u de la rafaga (total %u) | ultimo motivo %u: %s\n",
                (unsigned)intentosRafaga, (unsigned)WIFI_INTENTOS_RAFAGA, (unsigned)fallosWiFi,
                (unsigned)motivoDesconexion, textoMotivo(motivoDesconexion));
  iniciarWiFi();
}

#if DEBUG_TLS_443
// Conexion HTTPS de prueba que se mantiene abierta (keep-alive), con una
// peticion HEAD cada 10 s: trafico TLS sostenido, pero por el puerto 443.
WiFiClientSecure clienteTls443;

void probarTls443() {
  static uint32_t ultimo = 0, desde = 0, peticiones = 0;
  static bool abierta = false;

  if (!abierta || !clienteTls443.connected()) {
    if (abierta) {
      Log.printf("[TLS443] El servidor cerro la conexion tras %lu s (%lu peticiones)\n",
                    (unsigned long)((millis() - desde) / 1000), (unsigned long)peticiones);
      abierta = false;
    }
    if (millis() - ultimo < 5000) return;
    ultimo = millis();
    clienteTls443.stop();
    clienteTls443.setInsecure();
    Log.printf("[TLS443] Conectando a %s:443...\n", DEBUG_TLS_HOST);
    if (!clienteTls443.connect(DEBUG_TLS_HOST, 443)) {
      Log.println("[TLS443] No se pudo conectar");
      return;
    }
    abierta = true;
    desde = millis();
    peticiones = 0;
    Log.println("[TLS443] Conectado (TLS)");
    return;
  }

  if (millis() - ultimo < 10000) return;
  ultimo = millis();
  clienteTls443.printf("HEAD / HTTP/1.1\r\nHost: %s\r\nConnection: keep-alive\r\n\r\n",
                       DEBUG_TLS_HOST);
  String estado = clienteTls443.readStringUntil('\n');   // "HTTP/1.1 200 OK"
  estado.trim();
  for (int i = 0; i < 60; i++) {                         // descartar las cabeceras
    String linea = clienteTls443.readStringUntil('\n');
    if (linea.length() <= 1) break;
  }
  peticiones++;
  Log.printf("[TLS443] #%lu '%s' | conexion TLS abierta hace %lu s\n",
                (unsigned long)peticiones, estado.length() ? estado.c_str() : "(sin respuesta)",
                (unsigned long)((millis() - desde) / 1000));
}
#endif

void conectarMqtt() {
  if (ultimoIntentoMqtt != 0 && millis() - ultimoIntentoMqtt < esperaMqtt) return;
  ultimoIntentoMqtt = millis();

  Log.println("[MQTT] Conectando al broker...");
  clienteTLS.stop();   // limpiar la sesion TLS anterior
#if DEBUG_MQTT_MINIMO
  mqtt.setKeepAlive(30);
  if (mqtt.connect(MQTT_CLIENT_ID, MQTT_USUARIO, MQTT_CLAVE)) {
    Log.println("[MQTT] Conectado en modo MINIMO (keepalive 30 s, sin LWT, sin suscribir ni publicar).");
    fallosMqtt = 0;
    esperaMqtt = MQTT_ESPERA_MIN_MS;
    return;
  }
#else
  if (mqtt.connect(MQTT_CLIENT_ID, MQTT_USUARIO, MQTT_CLAVE,
                   TOPIC_ESTADO, 1, true, "{\"gateway_status\":\"OFFLINE\"}")) {
    mqtt.publish(TOPIC_ESTADO, "{\"gateway_status\":\"ONLINE\"}", true);
    mqtt.subscribe(TOPIC_CONFIG_NODOS, 1);
    mqtt.subscribe(TOPIC_CONFIG_PARAMETROS, 1);
    mqtt.subscribe(TOPIC_OTA, 1);
    mqtt.subscribe(TOPIC_DEBUG_CONFIG, 1);
    publicarAplicado();
    publicarEstadoDebug();
    publicarEstadoOta();
    Log.println("[MQTT] Conectado y suscripto a la configuracion.");
    fallosMqtt = 0;
    esperaMqtt = MQTT_ESPERA_MIN_MS;
    return;
  }
#endif

  fallosMqtt++;
  Log.printf("[MQTT] Fallo de conexión %u (rc=%d), reintento en %lu s.\n",
                (unsigned)fallosMqtt, mqtt.state(), (unsigned long)(esperaMqtt / 1000));
  esperaMqtt = min(esperaMqtt * 2, MQTT_ESPERA_MAX_MS);

  if (fallosMqtt >= MQTT_FALLOS_FORZAR_WIFI) {
    Log.println("[MQTT] Fallos repetidos: fuerzo la reconexión Wi-Fi.");
    fallosMqtt = 0;
    esperaMqtt = MQTT_ESPERA_MIN_MS;
    WiFi.disconnect();
    wifiConIP = false;
  }
}

// No bloquea: cada llamada hace a lo sumo un intento y vuelve.
void mantenerConexion() {
  if (inicioSinRed != 0 && millis() - inicioSinRed > MAX_SIN_RED_MS) {
    Log.println("[GATEWAY] 30 min sin broker: reinicio el ESP32.");
    vTaskDelay(100 / portTICK_PERIOD_MS);
    ESP.restart();
  }

  if (!wifiConIP) {
    redOk = false;
    if (inicioSinRed == 0) inicioSinRed = millis();
    if (wifiEstabaArriba) {             // se acaba de caer
      wifiEstabaArriba = false;
      clienteTLS.stop();                // el socket TLS ya no sirve
      Log.printf("\n[WIFI] Conexión perdida (motivo %u) tras %lu s conectado.\n",
                    (unsigned)motivoDesconexion,
                    (unsigned long)((millis() - conectadoDesde) / 1000));
      intentoTerminado = true;          // primer reintento en 2 s
      finIntentoMs = millis();
    }
    informarEsperaWiFi();
    reintentarWiFi();
    return;
  }

  if (!wifiEstabaArriba) {              // se acaba de conectar
    wifiEstabaArriba = true;
    conectadoDesde = millis();
    fallosWiFi = 0;
    intentosRafaga = 0;
    pausaAnunciada = false;
    pausaWiFi = WIFI_PAUSA_MIN_MS;
    Log.printf("[WIFI] Conectado a %s | IP %s | RSSI %d dBm | canal %d\n", WIFI_SSID,
                  WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    probarDnsBroker();
    iniciarOtaLocal();
    if (!ntpConfigurado) {
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      ntpConfigurado = true;
    }
    ultimoIntentoMqtt = 0;              // conectar al broker enseguida
  }

  // Cada 10 s: cuanto lleva conectado, para ver si se cae a los ~35 s.
  static uint32_t ultimoInformeConexion = 0;
  if (millis() - ultimoInformeConexion >= 10000) {
    ultimoInformeConexion = millis();
    Log.printf("[WIFI] t=%lu ms | conectado hace %lu s | RSSI %d dBm%s\n",
                  (unsigned long)millis(), (unsigned long)((millis() - conectadoDesde) / 1000),
                  WiFi.RSSI(), DEBUG_SIN_MQTT ? " | MQTT desactivado (DEBUG_SIN_MQTT)" : "");
  }

#if DEBUG_TLS_443
  probarTls443();
  redOk = false;
  inicioSinRed = 0;
  return;
#endif

#if DEBUG_SIN_MQTT
  redOk = false;          // el LED sigue indicando "sin broker"
  inicioSinRed = 0;       // que no reinicie el ESP32 a los 30 min
  return;
#endif

  if (!mqtt.connected()) {
    redOk = false;
    if (inicioSinRed == 0) inicioSinRed = millis();
    conectarMqtt();
  }

  redOk = mqtt.connected();
  if (redOk) inicioSinRed = 0;
}

// Descarga y graba el firmware pedido. Bloquea la tarea de red mientras
// dura (la radio sigue en el core 1). Si sale bien, reinicia el ESP32.
void ejecutarOta() {
  PedidoOta p = pedidoOta;
  pedidoOta.pendiente = false;

  fijarEstadoOta("descargando", nullptr, p.version);
  publicarEstadoOta();
  mqtt.loop();
  // Se libera la sesion TLS de MQTT: dos sesiones TLS a la vez dejan muy
  // poca memoria. Al terminar, mantenerConexion() reconecta sola.
  mqtt.disconnect();
  clienteTLS.stop();
  redOk = false;

  WiFiClientSecure cliente;
  cliente.setInsecure();   // igual que MQTT: la integridad la cubre el MD5
  HTTPClient http;
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);   // releases de GitHub redirigen
  http.setTimeout(OTA_INACTIVIDAD_MS);
  char error[96] = "";

  if (!http.begin(cliente, p.url)) {
    snprintf(error, sizeof(error), "url invalida");
  } else {
    int codigo = http.GET();
    int total = http.getSize();
    if (codigo != HTTP_CODE_OK) {
      snprintf(error, sizeof(error), "HTTP %d", codigo);
    } else if (total <= 0) {
      // Sin Content-Length no se puede saber si llego entero.
      snprintf(error, sizeof(error), "el servidor no informa el tamaño del archivo");
    } else if (!Update.begin((size_t)total)) {
      snprintf(error, sizeof(error), "no entra en la particion OTA (%d bytes): %s",
               total, Update.errorString());
    } else {
      Update.setMD5(p.md5);
      Log.printf("[OTA] Descargando %d bytes...\n", total);
      auto* flujo = http.getStreamPtr();   // WiFiClient / NetworkClient segun el core
      uint8_t buf[1024];
      size_t escritos = 0;
      int ultimoPct = -10;
      uint32_t ultimoDato = millis();
      while (escritos < (size_t)total) {
        size_t disp = flujo->available();
        if (disp) {
          size_t pedir = disp < sizeof(buf) ? disp : sizeof(buf);
          int n = flujo->readBytes(buf, pedir);
          if (n <= 0) continue;
          if (Update.write(buf, n) != (size_t)n) {
            snprintf(error, sizeof(error), "error al grabar: %s", Update.errorString());
            break;
          }
          escritos += n;
          ultimoDato = millis();
          int pct = (int)((uint64_t)escritos * 100 / total);
          if (pct >= ultimoPct + 10) { ultimoPct = pct; Log.printf("[OTA] %d%%\n", pct); }
        } else if (!http.connected() || millis() - ultimoDato > OTA_INACTIVIDAD_MS) {
          snprintf(error, sizeof(error), "descarga cortada en %u bytes", (unsigned)escritos);
          break;
        } else {
          vTaskDelay(5 / portTICK_PERIOD_MS);
        }
      }
      if (error[0]) {
        Update.abort();
      } else if (!Update.end(true)) {   // aca se verifica el MD5
        snprintf(error, sizeof(error), "%s", Update.errorString());
      }
    }
    http.end();
  }

  if (error[0]) {
    // Sigue con el firmware actual; el error se publica al reconectar.
    fijarEstadoOta("error", error, p.version);
    return;
  }

  nvs.begin("gateway", false);
  nvs.putString("ota_pedida", p.version);
  nvs.end();
  Log.printf("[OTA] Firmware v%s grabado y verificado. Reinicio.\n", p.version);
  vTaskDelay(500 / portTICK_PERIOD_MS);
  ESP.restart();
}

// Una vuelta de la tarea de red. Separada de TareaRed para poder probarla
// en la computadora (firmware/pruebas/prueba_gateway.cpp).
// Publica en gateway/log lo que se imprimio (hasta 20 lineas por vuelta).
void publicarConsola() {
  char linea[Consola::LINEA_MAX + 1];
  for (uint8_t i = 0; i < 20 && mqtt.connected(); i++) {
    const int n = Log.sacarLinea(linea, sizeof(linea));
    if (n < 0) return;
    if (n == 0) continue;   // lineas en blanco: no aportan
    mqtt.publish(TOPIC_LOG, (const uint8_t*)linea, n, false);
  }
}

void cicloRed() {
  mantenerConexion();
  if (wifiConIP) mqtt.loop();
  if (wifiConIP && otaLocalActiva) ArduinoOTA.handle();
  if (wifiConIP) publicarConsola();

  if (pedidoOta.pendiente) {
    if (wifiConIP) {
      ejecutarOta();
    } else {
      pedidoOta.pendiente = false;
      fijarEstadoOta("error", "sin Wi-Fi al momento de descargar", pedidoOta.version);
    }
    return;
  }
  if (estadoOtaPorPublicar) publicarEstadoOta();

  // Solo se saca de la cola lo que se puede publicar: sin conexion o sin
  // hora, las mediciones esperan en la cola en vez de perderse.
  Medicion m;
  while (mqtt.connected() && horaValida() && xQueueReceive(colaMediciones, &m, 0) == pdPASS) {
    publicarMedicion(m);
  }

  EventoDebug ev;
  while (xQueueReceive(colaEventosDebug, &ev, 0) == pdPASS) publicarEventoDebug(ev);

  Resumen r;
  if (xQueueReceive(buzonResumen, &r, 0) == pdPASS) {
    ultimoResumen = r;
    hayResumen = true;
    publicarAplicado();
  }
}

void TareaRed(void*) {
  for (;;) {
    cicloRed();
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

// =====================================================================
// RADIO (core 1)
// =====================================================================
void enviarBytes(const uint8_t* datos, size_t n, bool limpiar) {
  if (limpiar) {
    while (Serial2.available()) Serial2.read();   // restos de la ronda anterior
    receptor.reiniciar();
  }
#if DEBUG_SIN_TX_LORA
  Log.printf("[LoRa] t=%lu ms | TX DESACTIVADO (DEBUG_SIN_TX_LORA), no se envia nada\n",
                (unsigned long)millis());
#else
  Serial2.write(datos, n);
  Log.printf("[LoRa] t=%lu ms | TX %u bytes\n", (unsigned long)millis(), (unsigned)n);
#endif
}

void enviar(const Comando& c) { enviarBytes((const uint8_t*)&c, sizeof(c), true); }

void difundirMedir() {
  const ParametrosRed& p = planificador.parametros();
  Comando c = {MAGIA_GATEWAY, CMD_MEDIR, DIRECCION_TODOS, planificador.ronda(),
               p.estabilizacion_s, p.periodo_s};
  // MEDIR v3: el comando + la lista de los que todavia no acusaron. Define
  // el turno de cada uno para el ACK. Un nodo v2 lee solo el comando.
  const uint8_t* lista;
  const uint8_t n = planificador.listaMedir(&lista);
  uint8_t trama[sizeof(Comando) + 1 + MAX_NODOS];
  memcpy(trama, &c, sizeof(c));
  trama[sizeof(c)] = n;
  memcpy(trama + sizeof(c) + 1, lista, n);
  // Los ACK de la copia anterior ya se procesaron: no se limpia la UART
  // salvo en la primera copia.
  enviarBytes(trama, sizeof(c) + 1 + n, planificador.copiasMedir() == 1);
  if (planificador.copiasMedir() > 1) {
    char faltan[4 * MAX_NODOS + 1];
    size_t k = 0;
    faltan[0] = 0;
    for (uint8_t i = 0; i < n; i++)
      k += snprintf(faltan + k, sizeof(faltan) - k, i ? ", %02u" : "%02u", lista[i]);
    Log.printf("[LoRa TX] Orden de medir, copia %u (falta el ACK de: %s)\n",
               (unsigned)planificador.copiasMedir(), faltan);
  }

  if (rondaMarcada != planificador.ronda()) {
    // Todas las mediciones de la ronda llevan la misma hora: la del fin de
    // la ventana, que es el momento que representan.
    rondaMarcada = planificador.ronda();
    marcaRondaMs = millis() + (uint32_t)p.estabilizacion_s * 1000UL;
    Log.printf("\n[LoRa TX] Orden de medir a todas las estaciones (%u s)\n", p.estabilizacion_s);
  }
}

void pedirDato() {
  Comando c = {MAGIA_GATEWAY, CMD_ENVIAR, planificador.nodoActual(), planificador.ronda(), 0, 0};
  enviar(c);
  char nombre[16];
  nombreEstacion(nombre, sizeof(nombre), c.destino);
  if (planificador.reintentos() == 0)
    Log.printf("[LoRa TX] %s\n", nombre);
  else
    Log.printf("[LoRa TX] %s (reintento %u/%u)\n", nombre,
                  (unsigned)planificador.reintentos(), (unsigned)planificador.parametros().reintentos);
}

void encolar(const Medicion& m) {
  if (xQueueSend(colaMediciones, &m, 0) == pdPASS) return;
  // Cola llena: se descarta la mas vieja para hacer lugar a la nueva.
  Medicion vieja;
  xQueueReceive(colaMediciones, &vieja, 0);
  descartadas++;
  xQueueSend(colaMediciones, &m, 0);
}

void guardarInfoV3(const RespuestaV3& v) {
  InfoEstacion& i = infoEstacion[v.base.id_nodo];
  const bool primera = !i.valida;
  i.valida = true;
  i.firmware = v.ext.firmware;
  i.rssi_bajada = v.ext.rssi_bajada;
  i.ultima_medir = v.ext.ultima_medir;
  i.motivo_reinicio = v.ext.motivo_reinicio;
  i.radio_reinicios = v.ext.radio_reinicios;
  i.config_e220 = v.ext.config_e220;
  i.encendido_min = v.ext.encendido_min;
  if (primera || v.ext.arranques != i.arranques) {
    char nombre[16];
    nombreEstacion(nombre, sizeof(nombre), v.base.id_nodo);
    Log.printf("[LoRa] %s v%u.%u | arranque #%u (%s) | E220 %s\n", nombre,
               v.ext.firmware / 10, v.ext.firmware % 10, (unsigned)v.ext.arranques,
               textoReinicioCodigo(v.ext.motivo_reinicio), textoConfigE220(v.ext.config_e220));
  }
  i.arranques = v.ext.arranques;
}

void atenderAck(const Trama& t) {
  const AckMedir& a = t.ack;
  RecepcionAck rec = planificador.recibirAck(a.id_nodo, a.ronda, millis());
  if (rec == ACK_IGNORADO) return;
  char nombre[16];
  nombreEstacion(nombre, sizeof(nombre), a.id_nodo);
  if (rec == ACK_REPETIDO) return;
  uint8_t i = 0;
  while (i < planificador.cantidadNodos() && planificador.nodo(i) != a.id_nodo) i++;
  char subida[16] = "", bajada[24] = "";
  if (t.rssi_dbm) snprintf(subida, sizeof(subida), " | RSSI %d dBm", t.rssi_dbm);
  if (a.rssi_bajada) snprintf(bajada, sizeof(bajada), " | lo escuchó a %d dBm", a.rssi_bajada);
  Log.printf("[LoRa RX] ACK de MEDIR %s en %lu ms%s%s%s\n", nombre,
             (unsigned long)planificador.latenciaAck(i), subida, bajada,
             (a.estado & ACK_YA_MIDIENDO) ? " (ya estaba midiendo)" : "");
}

void atenderRespuesta(const Trama& t) {
  const Respuesta& r = t.respuesta.base;
  Recepcion rec = planificador.recibir(r, millis());
  if (rec == IGNORADA) return;

  for (uint8_t i = 0; i < planificador.cantidadNodos(); i++)
    if (planificador.nodo(i) == r.id_nodo) rssiRonda[i] = t.rssi_dbm;
  if (t.tipo == TRAMA_RESPUESTA_V3) guardarInfoV3(t.respuesta);

  char nombre[16];
  nombreEstacion(nombre, sizeof(nombre), r.id_nodo);
  if (rec == ACEPTADA_VIEJA) {
    // Respondio con una medicion de otra ronda: no escucho la orden de medir
    // (o se reinicio, si no tiene ninguna).
    Log.printf("[LoRa RX] %s sin medición nueva%s\n", nombre,
                  r.ronda == RONDA_NINGUNA ? " (se reinició)" : "");
    return;
  }
  char valores[64];
  textoValores(valores, sizeof(valores), r.estado, r.pm25, r.pm10, r.temperatura, r.humedad);
  char senal[40] = "";
  if (t.rssi_dbm) snprintf(senal, sizeof(senal), " | RSSI %d dBm", t.rssi_dbm);
  if (t.tipo == TRAMA_RESPUESTA_V3 && t.respuesta.ext.rssi_bajada) {
    size_t k = strlen(senal);
    snprintf(senal + k, sizeof(senal) - k, " (bajada %d)", t.respuesta.ext.rssi_bajada);
  }
  Log.printf("[LoRa RX] Mensaje recibido %s %s%s\n", nombre, valores, senal);

  if (!(r.estado & (ESTADO_PM_OK | ESTADO_TH_OK))) return;   // nada que publicar
  if (!planificador.parametros().publicar) {
    Log.println("[MQTT] Publicación desactivada");
    return;
  }
  if (!redOk) Log.printf("[MQTT] Sin conexión: %s queda en espera\n", nombre);
  Medicion m = {r.id_nodo, r.estado, marcaRondaMs, r.pm25, r.pm10, r.temperatura, r.humedad};
  encolar(m);
}

// Reinicia el E220 sin cortarle la alimentacion: pasar a modo configuracion
// (M0=M1=1) y volver a normal le hace correr su autochequeo.
bool configurarE220();   // mas abajo

void reiniciarRadio() {
  Log.printf("[LoRa] %u rondas sin ninguna respuesta: reinicio el E220\n",
             (unsigned)RONDAS_MUDAS_PARA_REINICIAR);
  digitalWrite(PIN_M0, HIGH);
  digitalWrite(PIN_M1, HIGH);
  delay(1000);
  digitalWrite(PIN_M0, LOW);
  digitalWrite(PIN_M1, LOW);
  delay(1000);
  while (Serial2.available()) Serial2.read();
  receptor.reiniciar();
  reiniciosRadio = reiniciosRadio + 1;
  configurarE220();   // por si el reinicio le borro la configuracion temporal
}

void cerrarRonda() {
  Resumen res;
  res.config.params = planificador.parametros();
  res.config.n = planificador.cantidadNodos();
  uint8_t frescas = 0, viejas = 0, sinRespuesta = 0;
  for (uint8_t i = 0; i < res.config.n; i++) {
    res.config.nodos[i] = planificador.nodo(i);
    res.desenlaces[i] = planificador.desenlace(i);
    res.sensores[i] = planificador.sensores(i);
    res.reiniciados[i] = planificador.reiniciado(i);
    if (res.desenlaces[i] == FRESCA) frescas++;
    else if (res.desenlaces[i] == VIEJA) viejas++;
    else if (res.desenlaces[i] == SIN_RESPUESTA) sinRespuesta++;
  }
  res.ronda = planificador.ronda();
  res.duracion_ms = planificador.duracionUltimaRonda();
  res.excedida = planificador.ultimaExcedida();
  res.descartadas = descartadas;
  res.copias_medir = planificador.copiasMedir();
  uint8_t acks = 0;
  for (uint8_t i = 0; i < res.config.n; i++) {
    res.ack[i] = planificador.ackMedir(i);
    res.latencia_ack[i] = (uint16_t)min<uint32_t>(planificador.latenciaAck(i), 65535);
    res.rssi[i] = rssiRonda[i];
    res.info[i] = infoEstacion[res.config.nodos[i]];
    if (res.ack[i]) acks++;
  }
  xQueueOverwrite(buzonResumen, &res);
  Log.printf("[LoRa] Ronda %u: %u/%u acusaron la orden de medir (%u copia%s) | %u con dato nuevo\n",
             (unsigned)res.ronda, (unsigned)acks, (unsigned)res.config.n,
             (unsigned)res.copias_medir, res.copias_medir == 1 ? "" : "s", (unsigned)frescas);

  rondaSinDatos = res.config.n > 0 && frescas == 0;

  // Ningun nodo contesto (ni con una medicion vieja): la radio no anda.
  if (res.config.n > 0 && frescas + viejas == 0) rondasMudas++;
  else rondasMudas = 0;
  if (rondasMudas >= RONDAS_MUDAS_PARA_REINICIAR) {
    rondasMudas = 0;
    reiniciarRadio();
  }
  (void)viejas;
  (void)sinRespuesta;
  if (res.excedida)
    Log.printf("[LoRa] La ronda superó el período de %u s\n", res.config.params.periodo_s);
}

// ---- Debug LoRa (core 1) ----
void emitirDebug(EventoDebug& e) {
  const uint32_t ahora = millis();
  // nodo 0 = sin completar: la del debug en curso, o la del que espera ronda.
  if (e.cfg.nodo == 0)
    e.cfg = (debugPendiente && !depurador.activo()) ? cfgDebugPendiente : depurador.config();
  const bool cancelado = e.tipo == EV_FIN && e.motivo == FIN_NINGUNO;
  e.pedido = cancelado ? 0 : depurador.pedidos();
  e.respuestas = cancelado ? 0 : depurador.respuestas();
  e.restante_ms = depurador.restante_ms(ahora);
  if (xQueueSend(colaEventosDebug, &e, 0) != pdPASS) {
    EventoDebug viejo;   // cola llena: se descarta el mas viejo
    xQueueReceive(colaEventosDebug, &viejo, 0);
    xQueueSend(colaEventosDebug, &e, 0);
  }
}

void emitirDebug(TipoEventoDebug tipo) {
  EventoDebug e = {};
  e.tipo = tipo;
  e.motivo = depurador.motivo();
  emitirDebug(e);
}

void atenderPedidoDebug() {
  ConfigDebug c;
  if (xQueueReceive(buzonDebug, &c, 0) != pdPASS) return;
  if (depurador.activo()) {          // uno nuevo (o detener) corta el actual
    depurador.detener();
    emitirDebug(EV_FIN);
  } else if (debugPendiente && !c.activo) {
    debugPendiente = false;
    EventoDebug e = {};
    e.tipo = EV_FIN;
      e.motivo = FIN_NINGUNO;          // cancelado antes de empezar
    e.cfg = cfgDebugPendiente;
    emitirDebug(e);
  }
  if (!c.activo) return;
  debugPendiente = true;
  cfgDebugPendiente = c;
  if (!planificador.enEspera()) {
    Log.println("[DEBUG] Pedido de debug: espero que termine la ronda en curso");
    emitirDebug(EV_ESPERANDO_RONDA);
  }
}

void tickDebug() {
  const uint32_t ahora = millis();
  if (debugPendiente && planificador.enEspera()) {
    debugPendiente = false;
    depurador.iniciar(cfgDebugPendiente, ahora);
    Log.printf("[DEBUG] Inicio: Estacion_%02u cada %u ms (timeout %u ms) durante %u s\n",
                  depurador.config().nodo, depurador.config().periodo_ms,
                  depurador.config().timeout_ms, depurador.config().duracion_s);
    emitirDebug(EV_INICIO);
  }
  switch (depurador.tick(ahora)) {
    case D_PEDIR: {
      Comando c = {MAGIA_GATEWAY, CMD_ENVIAR, depurador.config().nodo, planificador.ronda(), 0, 0};
      enviar(c);
      nCrudoDebug = 0;
      Log.printf("[DEBUG] Pedido #%lu a Estacion_%02u\n", (unsigned long)depurador.pedidos(),
                    depurador.config().nodo);
      break;
    }
    case D_SIN_RESPUESTA: {
      EventoDebug e = {};
      e.tipo = EV_SIN_RESPUESTA;
          e.nCrudo = nCrudoDebug;
      memcpy(e.crudo, crudoDebug, nCrudoDebug);
      emitirDebug(e);
      Log.printf("[DEBUG] Sin respuesta (%lu de %lu)\n", (unsigned long)depurador.respuestas(),
                    (unsigned long)depurador.pedidos());
      break;
    }
    case D_FIN:
      Log.println("[DEBUG] Fin por duracion cumplida: vuelven las rondas");
      emitirDebug(EV_FIN);
      break;
    default: break;
  }
}

// Una respuesta valida mientras el debug esta activo.
void atenderRespuestaDebug(const Respuesta& r) {
  EventoDebug e = {};
  e.nodo = r.id_nodo;
  if (depurador.recibir(r.id_nodo, millis())) {
    e.tipo = EV_RESPUESTA;
    e.latencia_ms = depurador.latencia();
    Log.printf("[DEBUG] Respondio Estacion_%02u en %lu ms (%lu de %lu)\n", r.id_nodo,
                  (unsigned long)e.latencia_ms,
                  (unsigned long)depurador.respuestas(), (unsigned long)depurador.pedidos());
  } else {
    e.tipo = EV_OTRO_NODO;   // tarde, de otro nodo, o sin pedido en curso
  }
  emitirDebug(e);
  nCrudoDebug = 0;
}

void loop() {
  ConfigRed nueva;
  if (xQueueReceive(buzonConfig, &nueva, 0) == pdPASS) {
    planificador.configurar(nueva.params, nueva.nodos, nueva.n);
  }
  atenderPedidoDebug();
  const bool enDebug = depurador.activo();

  while (Serial2.available()) {
    const uint8_t b = (uint8_t)Serial2.read();
    bytesRxLora = bytesRxLora + 1;
    if (enDebug && depurador.esperando() && nCrudoDebug < sizeof(crudoDebug)) crudoDebug[nCrudoDebug++] = b;
    receptor.empujar(b, millis());
  }
  {
    static const uint8_t MARCAS[] = {MAGIA_NODO, MAGIA_ACK};
    uint8_t rafaga[Receptor::TAM];
    const unsigned n = receptor.listo(millis(), rafaga);
    Trama t;
    if (n > 0 && interpretarRafaga(rafaga, n, rssiLora, MARCAS, sizeof(MARCAS), t)) {
      tramasValidasLora = tramasValidasLora + 1;
      if (t.tipo == TRAMA_ACK) {
        if (!enDebug) atenderAck(t);
      } else if (enDebug) {
        atenderRespuestaDebug(t.respuesta.base);
      } else {
        atenderRespuesta(t);
      }
    }
  }

  tickDebug();
  if (depurador.activo() || (debugPendiente && planificador.enEspera())) {
    delay(1);
    return;   // rondas en pausa mientras dura el debug
  }

  switch (planificador.tick(millis())) {
    case DIFUNDIR_MEDIR:
      if (planificador.copiasMedir() == 1)
        for (uint8_t i = 0; i < MAX_NODOS; i++) rssiRonda[i] = 0;
      difundirMedir();
      break;
    case PEDIR_DATO:      pedirDato();     break;
    case NODO_NO_CONTESTO: {
      char nombre[16];
      nombreEstacion(nombre, sizeof(nombre), planificador.nodoActual());
      Log.printf("[LoRa] %s no contestó, se le vuelve a pedir\n", nombre);
      break;
    }
    case NODO_SIN_RESPUESTA: {
      char nombre[16];
      nombreEstacion(nombre, sizeof(nombre), planificador.nodoPerdido());
      Log.printf("[LoRa] %s no respondió tras %u reintentos\n", nombre,
                    (unsigned)planificador.parametros().reintentos);
      break;
    }
    case RONDA_TERMINADA: cerrarRonda();   break;
    default: break;
  }
  delay(1);
}

// =====================================================================
// LED (core 1)
// =====================================================================
void parpadear(uint8_t veces, uint16_t encendido_ms, uint16_t pausa_final_ms) {
  for (uint8_t i = 0; i < veces; i++) {
    digitalWrite(LED_PIN, HIGH); vTaskDelay(encendido_ms / portTICK_PERIOD_MS);
    digitalWrite(LED_PIN, LOW);  vTaskDelay(encendido_ms / portTICK_PERIOD_MS);
  }
  vTaskDelay(pausa_final_ms / portTICK_PERIOD_MS);
}

// parpadeo rapido: sin Wi-Fi o sin broker | 2 parpadeos: la ultima ronda
// no trajo ningun dato | apagado: todo bien
void TareaLED(void*) {
  pinMode(LED_PIN, OUTPUT);
  for (;;) {
    if (!redOk) parpadear(1, 200, 0);
    else if (rondaSinDatos) parpadear(2, 150, 400);
    else { digitalWrite(LED_PIN, LOW); vTaskDelay(100 / portTICK_PERIOD_MS); }
  }
}

// =====================================================================
// Diagnostico (2.8.1)
// =====================================================================
const char* textoReinicio(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "encendido (se corto y volvio la alimentacion)";
    case ESP_RST_BROWNOUT: return "brownout (la tension cayo por debajo del minimo)";
    case ESP_RST_SW:       return "por software (ESP.restart: OTA, 30 min sin red, ...)";
    case ESP_RST_PANIC:    return "panic (excepcion del firmware)";
    case ESP_RST_INT_WDT:  return "watchdog de interrupciones";
    case ESP_RST_TASK_WDT: return "watchdog de tareas";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_EXT:      return "pin de reset externo";
    case ESP_RST_DEEPSLEEP:return "salida de deep sleep";
    case ESP_RST_SDIO:     return "SDIO";
    default:               return "desconocido";
  }
}

// Potencia de transmision del E220 del gateway (REG1 bits 1-0): 3 es la
// minima del modulo, 21 dBm en el E220-400T30D (10 dBm en el T22D). 0 es la
// maxima (30 dBm en el T30D), la que tenia hasta la 3.0.2.
const uint8_t E220_POTENCIA = 3;

// Configura el E220 de forma TEMPORAL (C2: no se graba en el modulo; se
// pierde si se le corta la alimentacion, y por eso se repite en cada
// arranque y tras cada reinicio de la radio):
//   REG3 bit 7    byte RSSI activado
//   REG1 bits 1-0 potencia E220_POTENCIA
// REG2 (canal) se reescribe con el mismo valor que tenia; nada mas se toca.
// Devuelve si el byte RSSI quedo activo.
bool configurarE220() {
  digitalWrite(PIN_M0, HIGH);
  digitalWrite(PIN_M1, HIGH);
  delay(300);
  // Lee o escribe REG1..REG3: la respuesta es C1 03 03 REG1 REG2 REG3.
  auto transaccion = [](const uint8_t* cmd, size_t n, uint8_t* r) -> bool {
    for (uint8_t intento = 0; intento < 3; intento++) {
      while (Serial2.available()) Serial2.read();
      Serial2.write(cmd, n);
      size_t k = 0;
      const uint32_t t0 = millis();
      while (k < 6 && millis() - t0 < 1000) {
        if (Serial2.available()) r[k++] = (uint8_t)Serial2.read();
        else delay(1);
      }
      if (k == 6 && r[0] == 0xC1 && r[1] == 0x03 && r[2] == 0x03) return true;
      delay(200);
    }
    return false;
  };
  uint8_t r[6];
  const uint8_t leer[] = {0xC1, 0x03, 0x03};
  bool leido = transaccion(leer, sizeof(leer), r);
  bool rssiOk = false, potenciaOk = false;
  if (leido) {
    const uint8_t reg1 = (uint8_t)((r[3] & ~0x03) | (E220_POTENCIA & 0x03));
    const uint8_t reg3 = (uint8_t)(r[5] | 0x80);
    if (r[3] != reg1 || r[5] != reg3) {
      const uint8_t escribir[] = {0xC2, 0x03, 0x03, reg1, r[4], reg3};
      leido = transaccion(escribir, sizeof(escribir), r);
    }
    if (leido) {
      rssiOk = r[5] & 0x80;
      potenciaOk = (r[3] & 0x03) == (E220_POTENCIA & 0x03);
      loraRegs[3] = r[3];   // para el diag: lo que quedo aplicado
      loraRegs[5] = r[5];
    }
  }
  digitalWrite(PIN_M0, LOW);
  digitalWrite(PIN_M1, LOW);
  delay(300);
  while (Serial2.available()) Serial2.read();
  receptor.reiniciar();
  // Si no se pudo, las tramas se reconocen igual (se prueba con y sin RSSI).
  rssiLora = rssiOk ? 1 : -1;
  Log.printf("[LoRa] Byte RSSI del E220: %s\n", rssiOk ? "activo" : "NO se pudo activar (sigue sin RSSI)");
  if (potenciaOk) Log.printf("[LoRa] Potencia del E220: codigo %u\n", (unsigned)E220_POTENCIA);
  else Log.println("[LoRa] Potencia del E220: NO se pudo fijar (sigue la que tenia)");
  return rssiOk;
}

void contarArranque() {
  nvs.begin("gateway", false);
  arranques = nvs.getUInt("arranques", 0) + 1;
  nvs.putUInt("arranques", arranques);
  nvs.end();
}

// Lee los 6 registros del E220 (modo configuracion M0=M1=1, comando
// C1 00 06) y vuelve a modo transparente. SOLO lectura: no se escribe nada.
// Si no contesta, el modulo esta sin alimentacion, trabado o danado.
bool leerRegistrosE220() {
  digitalWrite(PIN_M0, HIGH);
  digitalWrite(PIN_M1, HIGH);
  delay(300);
  bool ok = false;
  for (uint8_t intento = 0; intento < 3 && !ok; intento++) {
    while (Serial2.available()) Serial2.read();
    const uint8_t cmd[] = {0xC1, 0x00, 0x06};
    Serial2.write(cmd, sizeof(cmd));
    uint8_t r[9];
    size_t n = 0;
    const uint32_t t0 = millis();
    while (n < sizeof(r) && millis() - t0 < 1000) {
      if (Serial2.available()) r[n++] = (uint8_t)Serial2.read();
      else delay(1);
    }
    if (n == sizeof(r) && r[0] == 0xC1 && r[1] == 0x00 && r[2] == 0x06) {
      memcpy(loraRegs, r + 3, sizeof(loraRegs));
      ok = true;
    } else {
      delay(200);
    }
  }
  digitalWrite(PIN_M0, LOW);   // modo transparente, como siempre
  digitalWrite(PIN_M1, LOW);
  delay(300);
  while (Serial2.available()) Serial2.read();
  if (ok) {
    Log.printf("[LoRa] E220 responde: %02X %02X %02X %02X %02X %02X (canal %u)\n", loraRegs[0],
                  loraRegs[1], loraRegs[2], loraRegs[3], loraRegs[4], loraRegs[5], loraRegs[4]);
  } else {
    Log.println("[LoRa] El E220 NO responde a la lectura de configuracion");
  }
  return ok;
}

// =====================================================================
// SETUP
// =====================================================================
void setup() {
  btStop();
  Serial.begin(115200);

  pinMode(PIN_M0, OUTPUT);
  pinMode(PIN_M1, OUTPUT);
  digitalWrite(PIN_M0, LOW);   // E22 en modo transparente
  digitalWrite(PIN_M1, LOW);
  Serial2.begin(9600, SERIAL_8N1, RXD2, TXD2);

  motivoReinicio = textoReinicio(esp_reset_reason());
  Log.printf("[GATEWAY] Ultimo reinicio: %s\n", motivoReinicio);
  contarArranque();
  loraResponde = leerRegistrosE220();
  configurarE220();

  cargarConfig(configDeseada);
#if DEBUG_LORA
  // Fuera de los rangos de validarParametros() a proposito; no se guarda en
  // NVS, asi que al volver DEBUG_LORA a 0 arranca con la configuracion normal.
  configDeseada.params = {DEBUG_PERIODO_S, DEBUG_ESTABILIZACION_S, DEBUG_TIMEOUT_MS, DEBUG_PUBLICAR,
                          PARAMETROS_POR_DEFECTO.reintentos, PARAMETROS_POR_DEFECTO.pausa_reintento_ms};
  Log.println("\n[GATEWAY] *** MODO DEBUG LoRa: rondas rapidas, parametros remotos ignorados ***");
#if DEBUG_SIN_TX_LORA
  Log.println("[GATEWAY] *** DEBUG_SIN_TX_LORA: el E22 NO transmite ***");
#endif
#if DEBUG_SIN_MQTT
  Log.println("[GATEWAY] *** DEBUG_SIN_MQTT: no se conecta al broker ***");
#endif
#if DEBUG_MQTT_MINIMO
  Log.println("[GATEWAY] *** DEBUG_MQTT_MINIMO: MQTT solo con keepalive, sin publicar ni suscribir ***");
#endif
#if DEBUG_TLS_443
  Log.println("[GATEWAY] *** DEBUG_TLS_443: sin MQTT, conexion HTTPS sostenida a " DEBUG_TLS_HOST ":443 ***");
#endif
  {
    uint32_t peor = duracionMaximaRonda_ms(configDeseada.params, configDeseada.n);
    Log.printf("[GATEWAY] Ronda en el peor caso: %lu ms con %u nodos (periodo %u ms)%s\n",
                  (unsigned long)peor, (unsigned)configDeseada.n,
                  (unsigned)DEBUG_PERIODO_S * 1000u,
                  peor > DEBUG_PERIODO_S * 1000UL ? " -> NO ENTRA, las rondas se encadenan" : "");
  }
#endif
  planificador.configurar(configDeseada.params, configDeseada.nodos, configDeseada.n);
  planificador.arrancar(millis(), (uint16_t)(esp_random() & 0xFFFF), 3000);

  colaMediciones = xQueueCreate(LARGO_COLA_MEDICIONES, sizeof(Medicion));
  buzonConfig    = xQueueCreate(1, sizeof(ConfigRed));
  buzonResumen   = xQueueCreate(1, sizeof(Resumen));
  buzonDebug     = xQueueCreate(1, sizeof(ConfigDebug));
  colaEventosDebug = xQueueCreate(LARGO_COLA_DEBUG, sizeof(EventoDebug));

  WiFi.onEvent(alEventoWiFi);
  WiFi.disconnect(true);
  generarMac();
  configurarRadio();   // aplica la MAC aleatoria
  // Lo que la radio usa de verdad (si esp_wifi_set_mac fallo, la de fabrica).
  // Se lee de la radio: WiFi.macAddress() en el core 3.x devuelve ceros aca.
  {
    uint8_t m[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, m);
    Log.printf("[WIFI] MAC en uso %02X:%02X:%02X:%02X:%02X:%02X | SDK %s\n",
                  m[0], m[1], m[2], m[3], m[4], m[5], ESP.getSdkVersion());
  }
  escanearRed();
  iniciarWiFi();
  ultimoIntentoWiFi = millis();
  inicioSinRed = millis();

  // TLS: el canal va cifrado, pero setInsecure() no verifica el
  // certificado del servidor, asi que no protege contra suplantacion. La
  // correccion es cargar la raiz de Let's Encrypt con setCACert(); queda
  // pendiente hasta confirmar en la VM que cadena entrega nginx.
  clienteTLS.setInsecure();
  mqtt.setServer(MQTT_HOST, MQTT_PUERTO);
  mqtt.setBufferSize(2600);   // el reporte de estado no entra en los 256 de fabrica
  mqtt.setCallback(alRecibirMqtt);

  Log.printf("\n[GATEWAY] v" FIRMWARE_VERSION " | período %u s | ventana %u s | timeout %u ms | "
                "reintentos %u\n",
                configDeseada.params.periodo_s, configDeseada.params.estabilizacion_s,
                configDeseada.params.timeout_ms, (unsigned)configDeseada.params.reintentos);
  Log.print("[GATEWAY] Nodos:");
  for (uint8_t i = 0; i < configDeseada.n; i++) Log.printf(" %u", (unsigned)configDeseada.nodos[i]);
  Log.println(configDeseada.n ? "" : " ninguno");

  revisarOtaAnterior();
  xTaskCreatePinnedToCore(TareaRed, "red", 12288, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(TareaLED, "led", 2048, NULL, 1, NULL, 1);
}

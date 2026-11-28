/*
 * =====================================================================
 * NODO DE MEDICION v3.0 — protocolo LoRa v3 (ACK de MEDIR)
 * =====================================================================
 * Igual que el nodo v2 en lo que mide y como mide (ventana de medicion,
 * SDS011 dormido hasta la orden, promedio del tramo final), mas:
 *
 *  1. Red Wi-Fi propia "estacion_01" (o 02, ...), siempre encendida, con
 *     clave AP_CLAVE (secretos.h). Conectando la notebook a esa red:
 *       http://192.168.4.1            estado de la estacion (se actualiza solo)
 *       http://192.168.4.1/log        monitor serie
 *       http://192.168.4.1/actualizar subir un firmware nuevo (.bin)
 *       http://192.168.4.1/prueba     prueba de carga (para el multimetro)
 *     Tambien acepta OTA desde el IDE de Arduino (ArduinoOTA, clave OTA_CLAVE).
 *
 *  2. Auto-recuperacion:
 *     - Watchdog de tareas: si la radio o los sensores se cuelgan mas de
 *       60 s, el ESP32 se reinicia solo.
 *     - Si pasan 3 periodos sin escuchar nada del gateway, reinicia su E220
 *       y le revisa la configuracion; lo repite cada 3 periodos. Tras 4
 *       intentos sin exito reinicia el ESP32 (salvo que haya alguien
 *       conectado a su Wi-Fi: no corta una visita de mantenimiento).
 *
 *  3. Al arrancar lee la configuracion del E220 y corrige lo que no este
 *     bien (y solo eso, para no gastar su memoria): UART 9600 8N1, aire
 *     2,4 kbps (SF9), potencia 10 dBm, transmision transparente y byte
 *     RSSI activado. El canal y la direccion NO se tocan. Ver e220.h.
 *
 *  4. Protocolo v3 (protocolo.h): acusa la orden de medir con un ACK en su
 *     turno (solo con gateway 3.0: con uno v2 no acusa), y la respuesta lleva ademas el RSSI con que escucho al gateway,
 *     la ultima orden de medir que escucho, el motivo del ultimo reinicio,
 *     cuantas veces arranco, los reinicios de su radio y la version. Sigue
 *     funcionando con un gateway v2 (p. ej. la 2.0.4): este lee los
 *     primeros 22 bytes de la respuesta y no entiende el ACK.
 *
 *   Core 0: sensores (SDS011, DHT21) y ventana de medicion.
 *   Core 1: radio LoRa, Wi-Fi/pagina web y LED.
 *
 * Pines: E220 (RX 16, TX 17, M0 19, M1 18) | SDS011 (TX->33, RX->32)
 *        DHT21 (4) | LED (2)
 * Librerias: "DHT sensor library" (Adafruit) y su dependencia "Adafruit
 *            Unified Sensor". El SDS011 ya no usa libreria (sds011.h).
 * Esquema de particiones: el de fabrica ("Default 4MB with spiffs") ya
 * tiene lugar para OTA.
 *
 * LED:  fijo           -> midiendo (SDS011 despierto) o prueba de carga
 *       parpadeo       -> no llegan ordenes del gateway
 *       2 parpadeos    -> el DHT21 no respondio en la ultima medicion
 *       3 parpadeos    -> el SDS011 no respondio en la ultima medicion
 *       apagado        -> en reposo, todo bien
 * =====================================================================
 */
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include "DHT.h"
#include "sds011.h"   // SDS011 sin libreria externa

#if __has_include("secretos.h")
#include "secretos.h"
#else
#error "Falta secretos.h: copiar secretos.example.h como secretos.h y completarlo."
#endif

#include "protocolo.h"
#include "receptor.h"
#include "medicion.h"
#include "e220.h"
#include "registro.h"

// ======================= CONFIGURACION DEL NODO =======================
// Direccion LoRa, de 1 a 254. Es la misma que se carga en el panel web.
// Tambien da el nombre de su Wi-Fi: 1 -> "estacion_01".
const uint8_t ID_NODO = 2;
// ======================================================================

#define FIRMWARE_VERSION "3.0.1"
const uint8_t FIRMWARE_CODIGO = 30;   // el que viaja por LoRa: 30 = 3.0

#define RXD2    16
#define TXD2    17
#define PIN_M0  19
#define PIN_M1  18
#define RX_SDS  33   // TX del SDS011
#define TX_SDS  32   // RX del SDS011
#define DHTPIN  4
#define DHTTYPE DHT21
#define LED_PIN 2

// Si a los 5 s de despertarlo el SDS011 no entrego ninguna lectura, se le
// reenvia la orden una vez: a veces la primera se pierde.
const uint32_t REINTENTO_DESPERTAR_MS = 5000;
const uint32_t INTERVALO_DHT_MS = 2500;      // el DHT21 pide 2 s entre lecturas
const uint32_t PERIODO_INICIAL_S = 300;      // hasta escuchar la primera orden

// Auto-recuperacion
const uint32_t WATCHDOG_S = 60;
const uint8_t  PERIODOS_SIN_GATEWAY = 3;     // sin escuchar nada -> reinicio del E220
const uint8_t  REINICIOS_RADIO_ANTES_DE_REINICIAR = 4;

// Wi-Fi propio. Al minimo util (2 dBm) para bajar el consumo y el pico de
// corriente: alcanza para la notebook al pie de la columna. Si no se ve la
// red desde abajo, subir a WIFI_POWER_5dBm o WIFI_POWER_8_5dBm. El minimo
// absoluto del ESP32 es WIFI_POWER_MINUS_1dBm (pocos metros).
const wifi_power_t WIFI_POTENCIA = WIFI_POWER_2dBm;
const uint8_t WIFI_CANAL = 6;

// Prueba de carga: SDS011 encendido + una transmision LoRa por segundo.
const uint16_t PRUEBA_MAX_S = 120;

DHT dht(DHTPIN, DHTTYPE);
Sds011 sds;
WebServer web(80);
Preferences nvs;
Registro Log;

struct OrdenMedir {
  uint16_t ronda;
  uint8_t  estabilizacion_s;
};

QueueHandle_t buzonOrden;   // core 1 -> core 0, de un solo lugar
portMUX_TYPE muxResultado = portMUX_INITIALIZER_UNLOCKED;
ResultadoMedicion resultado = {RONDA_NINGUNA, 0, 0, 0, 0, 0, 0};

volatile bool     midiendo    = false;
volatile bool     errorSDS    = false;
volatile bool     errorDHT    = false;
volatile bool     huboMedicion = false;
volatile uint32_t ultimaOrden = 0;     // ultimo MEDIR escuchado
volatile uint32_t periodoMs   = PERIODO_INICIAL_S * 1000UL;
volatile uint32_t pruebaHastaMs = 0;   // 0 = sin prueba de carga
volatile bool     pruebaActiva = false;

// ---- Radio (core 1) ----
Receptor receptor;
bool     rssiActivo = false;           // el E220 agrega el byte RSSI
uint32_t ultimoContacto = 0;           // ultima trama valida del gateway
uint16_t ultimaRondaMedir = RONDA_NINGUNA;
int8_t   rssiBajada = 0;               // dBm de la ultima trama del gateway
int8_t   rssiUltimoPedido = 0;
uint32_t ultimoMedirMs = 0;
bool     ackPendiente = false;
uint32_t tAck = 0;
AckMedir ack;
uint8_t  reiniciosRadioSeguidos = 0;
uint32_t tUltimoReinicioRadio = 0;

// Contadores (desde el arranque)
uint32_t cMedir = 0, cAcks = 0, cPedidos = 0, cRespuestas = 0, cOtras = 0, cIlegibles = 0;
uint16_t radioReinicios = 0;

// ---- E220 ----
ConfigE220    estadoE220 = E220_SIN_LEER;
RegistrosE220 regsAntes = {}, regsAhora = {};
bool          regsLeidos = false;

// ---- Arranque ----
uint8_t  motivoReinicio = 0;
uint16_t arranques = 0;
char     nombreRed[16];

// ========================= SENSORES (core 0) ==========================
void TareaSensores(void*) {
  esp_task_wdt_add(NULL);
  VentanaMedicion ventana;
  uint32_t ultimoDHT = 0;
  bool hubLecturaSDS = false;
  bool reintentado = false;
  bool sdsPorPrueba = false;

  for (;;) {
    esp_task_wdt_reset();
    uint32_t ahora = millis();

    OrdenMedir orden;
    if (xQueueReceive(buzonOrden, &orden, 0) == pdPASS &&
        ventana.iniciar(orden.ronda, orden.estabilizacion_s, ahora)) {
      while (Serial1.available()) Serial1.read();
      sds.wakeup();
      midiendo = true;
      hubLecturaSDS = false;
      reintentado = false;
      ultimoDHT = ahora;
    }

    // Prueba de carga: el SDS011 queda despierto mientras dure.
    if (pruebaActiva && !sdsPorPrueba) {
      sdsPorPrueba = true;
      if (!ventana.activa()) sds.wakeup();
    } else if (!pruebaActiva && sdsPorPrueba) {
      sdsPorPrueba = false;
      if (!ventana.activa()) sds.sleep();
    }

    if (ventana.activa()) {
      float p25, p10;
      if (sds.read(&p25, &p10) == 0) {
        hubLecturaSDS = true;
        ventana.agregarPM(p25, p10, ahora);
      } else if (!hubLecturaSDS && !reintentado &&
                 ventana.transcurrido(ahora) > REINTENTO_DESPERTAR_MS) {
        sds.wakeup();
        reintentado = true;
        Log.println("[SDS011] No responde, reintento");
      }

      if (ventana.enTramoDePromedio(ahora) && ahora - ultimoDHT >= INTERVALO_DHT_MS) {
        // readHumidity reutiliza la lectura que acaba de hacer readTemperature.
        ventana.agregarTH(dht.readTemperature(), dht.readHumidity(), ahora);
        ultimoDHT = ahora;
      }

      if (ventana.vencida(ahora)) {
        ResultadoMedicion r = ventana.cerrar();
        if (!pruebaActiva) sds.sleep();
        portENTER_CRITICAL(&muxResultado);
        resultado = r;
        portEXIT_CRITICAL(&muxResultado);
        midiendo = false;
        huboMedicion = true;
        errorSDS = !(r.estado & ESTADO_PM_OK);
        errorDHT = !(r.estado & ESTADO_TH_OK);

        char valores[64];
        textoValores(valores, sizeof(valores), r.estado, r.pm25, r.pm10, r.temperatura, r.humedad);
        Log.printf("[Sensores] Medición lista (ronda %u) %s\n", (unsigned)r.ronda, valores);
        if (errorSDS) Log.println("[SDS011] Sin lecturas");
        if (errorDHT) Log.println("[DHT21] Sin lecturas, revisar cableado");
      }
    }

    vTaskDelay(100 / portTICK_PERIOD_MS);
  }
}

// ============================= E220 ===================================
// Manda un comando en modo configuracion y espera `largo` bytes de vuelta
// que empiecen con C1. Hasta 3 intentos.
bool transaccionE220(const uint8_t* cmd, size_t n, uint8_t* r, size_t largo) {
  for (uint8_t intento = 0; intento < 3; intento++) {
    esp_task_wdt_reset();
    while (Serial2.available()) Serial2.read();
    Serial2.write(cmd, n);
    size_t k = 0;
    const uint32_t t0 = millis();
    while (k < largo && millis() - t0 < 1000) {
      if (Serial2.available()) r[k++] = (uint8_t)Serial2.read();
      else delay(1);
    }
    if (k == largo && r[0] == 0xC1) return true;
    delay(200);
  }
  return false;
}

bool leerE220(RegistrosE220& regs) {
  const uint8_t cmd[] = {0xC1, 0x00, 0x06};
  uint8_t r[9];
  if (!transaccionE220(cmd, sizeof(cmd), r, sizeof(r)) || r[1] != 0x00 || r[2] != 0x06) return false;
  regs = {r[3], r[4], r[5], r[6], r[7], r[8]};
  return true;
}

void modoConfiguracion(bool si) {
  digitalWrite(PIN_M0, si ? HIGH : LOW);
  digitalWrite(PIN_M1, si ? HIGH : LOW);
  delay(si ? 300 : 300);
  if (!si) {
    while (Serial2.available()) Serial2.read();
    receptor.reiniciar();
  }
}

// Lee la configuracion, corrige lo que haga falta (escritura permanente,
// solo si algo difiere) y la vuelve a leer para confirmar.
void revisarE220() {
  modoConfiguracion(true);
  RegistrosE220 r;
  if (!leerE220(r)) {
    estadoE220 = E220_NO_RESPONDE;
    modoConfiguracion(false);
    Log.println("[E220] NO responde en modo configuración (¿alimentación? ¿M0/M1?)");
    return;
  }
  if (!regsLeidos) regsAntes = r;   // como estaba al arrancar
  regsLeidos = true;
  const RegistrosE220 d = registrosDeseados(r);
  if (registrosIguales(r, d)) {
    estadoE220 = E220_OK;
    regsAhora = r;
  } else {
    Log.printf("[E220] Corrijo: REG0 %02X->%02X REG1 %02X->%02X REG3 %02X->%02X\n", r.reg0,
               d.reg0, r.reg1, d.reg1, r.reg3, d.reg3);
    const uint8_t cmd[] = {0xC0, 0x02, 0x04, d.reg0, d.reg1, d.reg2, d.reg3};
    uint8_t eco[7];
    transaccionE220(cmd, sizeof(cmd), eco, sizeof(eco));
    delay(100);
    RegistrosE220 v;
    if (leerE220(v) && registrosIguales(v, d)) {
      estadoE220 = E220_CORREGIDA;
      regsAhora = v;
    } else {
      estadoE220 = E220_NO_SE_PUDO;
      regsAhora = leerE220(v) ? v : r;
    }
  }
  modoConfiguracion(false);
  rssiActivo = regsAhora.reg3 & 0x80;
  Log.printf("[E220] %s | canal %u | aire %s | %d dBm | RSSI %s | regs %02X %02X %02X %02X %02X %02X\n",
             textoConfigE220(estadoE220), regsAhora.reg2, textoAire(regsAhora.reg0),
             potenciaDbm(regsAhora.reg1), rssiActivo ? "si" : "no", regsAhora.addh, regsAhora.addl,
             regsAhora.reg0, regsAhora.reg1, regsAhora.reg2, regsAhora.reg3);
}

// Reinicio del E220 sin cortarle la alimentacion: pasar por modo
// configuracion le hace correr su autochequeo. De paso se revisa la config.
void reiniciarRadio(const char* motivo) {
  Log.printf("[LoRa] Reinicio el E220: %s\n", motivo);
  radioReinicios++;
  revisarE220();
}

// =========================== RADIO (core 1) ===========================
void transmitir(const void* datos, size_t n) {
  Serial2.write((const uint8_t*)datos, n);
}

void responder() {
  portENTER_CRITICAL(&muxResultado);
  ResultadoMedicion r = resultado;
  portEXIT_CRITICAL(&muxResultado);

  RespuestaV3 resp;
  resp.base.magia       = MAGIA_NODO;
  resp.base.id_nodo     = ID_NODO;
  resp.base.ronda       = r.ronda;
  resp.base.estado      = r.estado;
  resp.base.muestras_pm = r.muestras_pm;
  resp.base.pm25        = r.pm25;
  resp.base.pm10        = r.pm10;
  resp.base.temperatura = r.temperatura;
  resp.base.humedad     = r.humedad;
  resp.ext.version         = VERSION_PROTOCOLO;
  resp.ext.firmware        = FIRMWARE_CODIGO;
  resp.ext.rssi_bajada     = rssiUltimoPedido;
  resp.ext.ultima_medir    = ultimaRondaMedir;
  resp.ext.motivo_reinicio = motivoReinicio;
  resp.ext.arranques       = arranques;
  resp.ext.radio_reinicios = radioReinicios;
  resp.ext.config_e220     = estadoE220;
  const uint32_t min = millis() / 60000UL;
  resp.ext.encendido_min   = min > 65535 ? 65535 : (uint16_t)min;
  transmitir(&resp, sizeof(resp));
  cRespuestas++;
  Log.printf("[LoRa TX] Datos de la ronda %u enviados al gateway\n", (unsigned)r.ronda);
}

void atenderComando(const Trama& t) {
  const Comando& c = t.comando;
  ultimoContacto = millis();
  reiniciosRadioSeguidos = 0;
  if (t.rssi_dbm) rssiBajada = rssiCorto(t.rssi_dbm);

  if (c.tipo == CMD_MEDIR) {
    cMedir++;
    ultimaOrden = millis();
    ultimoMedirMs = millis();
    if (c.periodo_s > 0) periodoMs = (uint32_t)c.periodo_s * 1000UL;
    const bool repetida = c.ronda == ultimaRondaMedir;
    OrdenMedir orden = {c.ronda, c.estabilizacion_s};
    xQueueOverwrite(buzonOrden, &orden);
    if (!repetida) {
      ultimaRondaMedir = c.ronda;
      Log.printf("\n[LoRa RX] Orden de medir, ronda %u (%u s)\n", (unsigned)c.ronda,
                 c.estabilizacion_s);
      if (t.rssi_dbm) Log.printf("[LoRa RX] RSSI %d dBm\n", t.rssi_dbm);
    }

    // Turno del ACK: la posicion en la lista de la orden. Sin lista (gateway
    // v2) no se acusa: no lo entenderia, y el ACK podria pisar la copia
    // siguiente de la orden. Si la lista no me nombra, ya me lo recibio.
    uint8_t turno = 0;
    for (uint8_t i = 0; i < t.n_lista; i++)
      if (t.lista[i] == ID_NODO) { turno = (uint8_t)(i + 1); break; }
    if (turno == 0) return;
    ack.magia = MAGIA_ACK;
    ack.id_nodo = ID_NODO;
    ack.ronda = c.ronda;
    ack.rssi_bajada = t.rssi_dbm ? rssiCorto(t.rssi_dbm) : 0;
    ack.estado = (repetida ? ACK_YA_MIDIENDO : 0);
    if (huboMedicion) ack.estado |= (errorSDS ? 0 : ACK_PM_OK) | (errorDHT ? 0 : ACK_TH_OK);
    tAck = millis() + (uint32_t)turno * SLOT_ACK_MS;
    ackPendiente = true;
  } else if (c.tipo == CMD_ENVIAR) {
    if (c.destino != ID_NODO) { cOtras++; return; }
    cPedidos++;
    rssiUltimoPedido = t.rssi_dbm ? rssiCorto(t.rssi_dbm) : 0;
    if (t.rssi_dbm) Log.printf("[LoRa RX] Pedido de datos (RSSI %d dBm)\n", t.rssi_dbm);
    else Log.println("[LoRa RX] Pedido de datos");
    ackPendiente = false;   // no deberia haber uno, pero el pedido manda
    responder();
  }
}

void atenderRadio() {
  while (Serial2.available()) receptor.empujar((uint8_t)Serial2.read(), millis());
  uint8_t rafaga[Receptor::TAM];
  const unsigned n = receptor.listo(millis(), rafaga);
  if (n > 0) {
    static const uint8_t MARCAS[] = {MAGIA_GATEWAY};
    Trama t;
    if (interpretarRafaga(rafaga, n, rssiActivo ? 1 : 0, MARCAS, 1, t)) atenderComando(t);
    else if (rafaga[0] != MAGIA_NODO && rafaga[0] != MAGIA_ACK && rafaga[0] != MAGIA_PRUEBA)
      cIlegibles++;   // lo de otros nodos no cuenta como ilegible
    else cOtras++;
  }

  if (ackPendiente && (int32_t)(millis() - tAck) >= 0) {
    ackPendiente = false;
    transmitir(&ack, sizeof(ack));
    cAcks++;
    Log.printf("[LoRa TX] ACK de la orden de medir (ronda %u)\n", (unsigned)ack.ronda);
  }
}

// Sin noticias del gateway: reinicio del E220 cada PERIODOS_SIN_GATEWAY
// periodos y, si no alcanza, del ESP32.
void supervisarEnlace() {
  const uint32_t ahora = millis();
  const uint32_t limite = PERIODOS_SIN_GATEWAY * periodoMs + 60000UL;
  const uint32_t desde = tUltimoReinicioRadio > ultimoContacto ? tUltimoReinicioRadio : ultimoContacto;
  if (ahora - desde < limite) return;
  tUltimoReinicioRadio = ahora;
  if (reiniciosRadioSeguidos >= REINICIOS_RADIO_ANTES_DE_REINICIAR) {
    if (WiFi.softAPgetStationNum() > 0) {
      Log.println("[LoRa] Sigo sin gateway, pero hay alguien conectado: no reinicio el ESP32");
      return;
    }
    Log.println("[LoRa] Sigo sin gateway tras reiniciar el E220: reinicio el ESP32");
    delay(200);
    ESP.restart();
  }
  reiniciosRadioSeguidos++;
  char motivo[48];
  snprintf(motivo, sizeof(motivo), "%lu min sin escuchar al gateway",
           (unsigned long)((ahora - ultimoContacto) / 60000UL));
  reiniciarRadio(motivo);
}

// Prueba de carga: una transmision por segundo (marca que nadie interpreta).
void tickPrueba() {
  static uint32_t ultimaTx = 0;
  static uint16_t numero = 0;
  const uint32_t ahora = millis();
  if (!pruebaActiva) return;
  if ((int32_t)(ahora - pruebaHastaMs) >= 0) {
    pruebaActiva = false;
    pruebaHastaMs = 0;
    Log.printf("[PRUEBA] Fin de la prueba de carga (%u transmisiones)\n", numero);
    return;
  }
  if (ahora - ultimaTx < 1000) return;
  ultimaTx = ahora;
  uint8_t trama[30] = {MAGIA_PRUEBA, ID_NODO};
  numero++;
  transmitir(trama, sizeof(trama));
}

// ============================ LED (core 1) ============================
void parpadear(uint8_t veces, uint16_t encendido_ms, uint16_t pausa_final_ms) {
  for (uint8_t i = 0; i < veces; i++) {
    digitalWrite(LED_PIN, HIGH); vTaskDelay(encendido_ms / portTICK_PERIOD_MS);
    digitalWrite(LED_PIN, LOW);  vTaskDelay(encendido_ms / portTICK_PERIOD_MS);
  }
  vTaskDelay(pausa_final_ms / portTICK_PERIOD_MS);
}

bool sinOrdenes() { return millis() - ultimaOrden > 2 * periodoMs + 30000UL; }

void TareaLED(void*) {
  pinMode(LED_PIN, OUTPUT);
  bool avisado = false;
  for (;;) {
    // Sin ordenes durante dos periodos y medio: el nodo quedo fuera de la red.
    bool sin = sinOrdenes();
    if (sin && !avisado) Log.println("[LoRa] Sin órdenes del gateway");
    avisado = sin;
    if (midiendo || pruebaActiva) {
      digitalWrite(LED_PIN, HIGH);
      vTaskDelay(100 / portTICK_PERIOD_MS);
    } else if (sin) {
      parpadear(1, 200, 0);
    } else if (errorDHT) {
      parpadear(2, 150, 400);
    } else if (errorSDS) {
      parpadear(3, 150, 400);
    } else {
      digitalWrite(LED_PIN, LOW);
      vTaskDelay(100 / portTICK_PERIOD_MS);
    }
  }
}

// ========================== PAGINA WEB (core 1) =======================
const char* ESTILO =
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<style>body{font-family:sans-serif;margin:12px;max-width:720px}"
    "table{border-collapse:collapse;width:100%}td{border-bottom:1px solid #ddd;padding:4px}"
    "td:first-child{color:#555;width:45%}h2{margin-top:20px}a{margin-right:12px}"
    ".mal{color:#b00;font-weight:bold}.bien{color:#070}</style>";

String fila(const char* nombre, const String& valor) {
  return String("<tr><td>") + nombre + "</td><td>" + valor + "</td></tr>";
}

String hace(uint32_t desdeMs) {
  if (desdeMs == 0) return "nunca";
  uint32_t s = (millis() - desdeMs) / 1000;
  if (s < 120) return "hace " + String(s) + " s";
  return "hace " + String(s / 60) + " min";
}

String textoRegs(const RegistrosE220& r) {
  char b[40];
  snprintf(b, sizeof(b), "%02X %02X %02X %02X %02X %02X", r.addh, r.addl, r.reg0, r.reg1, r.reg2, r.reg3);
  return b;
}

String textoReinicioLargo(uint8_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "encendido (se cortó y volvió la alimentación)";
    case ESP_RST_BROWNOUT: return "<span class=mal>brownout (la tensión cayó)</span>";
    case ESP_RST_SW:       return "por software (OTA o auto-recuperación)";
    case ESP_RST_PANIC:    return "<span class=mal>panic (excepción del firmware)</span>";
    case ESP_RST_TASK_WDT:
    case ESP_RST_INT_WDT:
    case ESP_RST_WDT:      return "<span class=mal>watchdog (algo se colgó)</span>";
    case ESP_RST_EXT:      return "botón de reset";
    default:               return textoReinicioCodigo(r);
  }
}

void paginaEstado() {
  portENTER_CRITICAL(&muxResultado);
  ResultadoMedicion r = resultado;
  portEXIT_CRITICAL(&muxResultado);
  char valores[64];
  textoValores(valores, sizeof(valores), r.estado, r.pm25, r.pm10, r.temperatura, r.humedad);

  String h;
  h.reserve(4096);
  h += "<!doctype html><html><head><meta charset=utf-8><meta http-equiv=refresh content=5>";
  h += "<title>"; h += nombreRed; h += "</title>"; h += ESTILO; h += "</head><body>";
  h += "<h1>"; h += nombreRed; h += "</h1>";
  h += "<a href=/log>Monitor serie</a><a href=/prueba>Prueba de carga</a><a href=/actualizar>Actualizar firmware</a>";

  h += "<h2>Estación</h2><table>";
  h += fila("Dirección LoRa", String(ID_NODO));
  h += fila("Firmware", FIRMWARE_VERSION);
  h += fila("Encendida", String(millis() / 60000UL) + " min");
  h += fila("Último reinicio", textoReinicioLargo(motivoReinicio));
  h += fila("Arranques (desde la v3)", String(arranques));
  h += fila("Memoria libre", String(ESP.getFreeHeap() / 1024) + " kB");
  h += fila("Conectados a este Wi-Fi", String(WiFi.softAPgetStationNum()));
  h += "</table>";

  h += "<h2>Enlace con el gateway</h2><table>";
  bool sin = sinOrdenes();
  h += fila("Estado", sin ? "<span class=mal>sin órdenes del gateway</span>" : "<span class=bien>recibe órdenes</span>");
  h += fila("Última trama del gateway", hace(ultimoContacto));
  h += fila("Última orden de medir", hace(ultimoMedirMs) + (ultimaRondaMedir ? " (ronda " + String(ultimaRondaMedir) + ")" : ""));
  h += fila("RSSI del gateway (última trama)", rssiBajada ? String(rssiBajada) + " dBm" : "sin dato");
  h += fila("Período", String(periodoMs / 1000) + " s");
  h += fila("Órdenes de medir / ACK enviados", String(cMedir) + " / " + String(cAcks));
  h += fila("Pedidos de datos / respuestas", String(cPedidos) + " / " + String(cRespuestas));
  h += fila("Tramas de otros / ilegibles", String(cOtras) + " / " + String(cIlegibles));
  h += fila("Reinicios del E220", String(radioReinicios));
  h += "</table>";

  h += "<h2>Módulo E220</h2><table>";
  h += fila("Configuración", estadoE220 == E220_OK || estadoE220 == E220_CORREGIDA
                                 ? String("<span class=bien>") + textoConfigE220(estadoE220) + "</span>"
                                 : String("<span class=mal>") + textoConfigE220(estadoE220) + "</span>");
  if (regsLeidos) {
    h += fila("Canal", String(regsAhora.reg2) + " (" + String(410.125 + regsAhora.reg2, 3) + " MHz)");
    h += fila("Velocidad en el aire", textoAire(regsAhora.reg0));
    h += fila("Potencia", String(potenciaDbm(regsAhora.reg1)) + " dBm");
    h += fila("Byte RSSI", rssiActivo ? "activo" : "no");
    h += fila("Registros al arrancar", textoRegs(regsAntes));
    h += fila("Registros ahora", textoRegs(regsAhora));
  }
  h += "</table>";

  h += "<h2>Última medición</h2><table>";
  h += fila("Ronda", r.ronda ? String(r.ronda) : String("todavía no midió"));
  h += fila("PM2.5 | PM10 | T | HR", valores);
  h += fila("Lecturas del SDS011 promediadas", String(r.muestras_pm));
  h += fila("Midiendo ahora", midiendo ? "sí" : "no");
  h += "</table>";
  if (pruebaActiva)
    h += "<p class=mal>Prueba de carga en curso: " + String((pruebaHastaMs - millis()) / 1000) + " s</p>";
  h += "</body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void paginaLog() {
  web.send(200, "text/plain; charset=utf-8", Log.texto());
}

void paginaPrueba() {
  if (web.hasArg("s")) {
    long s = web.arg("s").toInt();
    if (s > 0) {
      if (s > PRUEBA_MAX_S) s = PRUEBA_MAX_S;
      pruebaHastaMs = millis() + (uint32_t)s * 1000UL;
      if (pruebaHastaMs == 0) pruebaHastaMs = 1;
      pruebaActiva = true;
      Log.printf("[PRUEBA] Prueba de carga por %ld s: SDS011 encendido + 1 TX LoRa por segundo\n", s);
    } else {
      pruebaHastaMs = millis();   // la corta tickPrueba
    }
    web.sendHeader("Location", "/prueba");
    web.send(303);
    return;
  }
  String h = "<!doctype html><html><head><meta charset=utf-8>";
  if (pruebaActiva) h += "<meta http-equiv=refresh content=2>";
  h += ESTILO;
  h += "</head><body><h1>Prueba de carga</h1><p><a href=/>Volver</a></p>";
  h += "<p>Deja el SDS011 encendido (ventilador + láser) y transmite por LoRa una vez por "
       "segundo, para ver con el multímetro en MIN/MAX cuánto cae la tensión en el peor caso. "
       "Mientras dure puede chocar con las rondas del gateway: usarla solo en la visita.</p>";
  if (pruebaActiva) {
    h += "<p class=mal>En curso: quedan " + String((pruebaHastaMs - millis()) / 1000) + " s</p>";
    h += "<p><a href='/prueba?s=0'>Detener</a></p>";
  } else {
    h += "<p><a href='/prueba?s=30'>30 s</a><a href='/prueba?s=60'>60 s</a><a href='/prueba?s=120'>120 s</a></p>";
  }
  h += "</body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void paginaActualizar() {
  String h = "<!doctype html><html><head><meta charset=utf-8>";
  h += ESTILO;
  h += "</head><body><h1>Actualizar firmware</h1><p><a href=/>Volver</a></p>"
       "<p>En el IDE de Arduino: Sketch &gt; Export Compiled Binary, y elegir el archivo "
       "<b>nodo_v3.ino.bin</b> (no el que dice bootloader ni merged). Ojo: cada estación lleva su "
       "propio ID_NODO.</p>"
       "<form method=POST action=/actualizar enctype=multipart/form-data>"
       "<input type=file name=bin accept=.bin> <input type=submit value=Subir></form>"
       "</body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void finActualizar() {
  const bool ok = !Update.hasError();
  web.send(200, "text/html; charset=utf-8",
           ok ? "<meta charset=utf-8>Listo. La estación se reinicia con el firmware nuevo..."
              : "<meta charset=utf-8>Falló la actualización: sigue con el firmware que tenía. Ver /log");
  if (ok) {
    Log.println("[OTA] Actualización completa, reinicio");
    delay(1000);
    ESP.restart();
  }
}

void subiendoActualizacion() {
  HTTPUpload& u = web.upload();
  esp_task_wdt_reset();
  if (u.status == UPLOAD_FILE_START) {
    Log.printf("[OTA] Recibiendo %s\n", u.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Log);
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (Update.write(u.buf, u.currentSize) != u.currentSize) Update.printError(Log);
  } else if (u.status == UPLOAD_FILE_END) {
    if (Update.end(true)) Log.printf("[OTA] %u bytes grabados\n", (unsigned)u.totalSize);
    else Update.printError(Log);
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    Log.println("[OTA] Subida cortada");
  }
}

void iniciarWiFi() {
  snprintf(nombreRed, sizeof(nombreRed), "estacion_%02u", (unsigned)ID_NODO);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(nombreRed, AP_CLAVE, WIFI_CANAL, 0, 2);
  WiFi.setTxPower(WIFI_POTENCIA);

  web.on("/", paginaEstado);
  web.on("/log", paginaLog);
  web.on("/prueba", paginaPrueba);
  web.on("/actualizar", HTTP_GET, paginaActualizar);
  web.on("/actualizar", HTTP_POST, finActualizar, subiendoActualizacion);
  web.onNotFound([]() { web.send(404, "text/plain", "No existe"); });
  web.begin();

  char host[16];
  snprintf(host, sizeof(host), "estacion-%02u", (unsigned)ID_NODO);
  ArduinoOTA.setHostname(host);
  ArduinoOTA.setPassword(OTA_CLAVE);
  ArduinoOTA.onStart([]() { Log.println("[OTA] Inicio (IDE)"); });
  ArduinoOTA.onProgress([](unsigned int, unsigned int) { esp_task_wdt_reset(); });
  ArduinoOTA.onError([](ota_error_t e) { Log.printf("[OTA] Error %u\n", (unsigned)e); });
  ArduinoOTA.begin();

  Log.printf("[WiFi] Red \"%s\" en http://%s\n", nombreRed, WiFi.softAPIP().toString().c_str());
}

// ============================== LOOP ==================================
void loop() {
  esp_task_wdt_reset();
  atenderRadio();
  tickPrueba();
  supervisarEnlace();
  web.handleClient();
  ArduinoOTA.handle();
  delay(2);
}

// =============================== SETUP ================================
void iniciarWatchdog() {
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms = WATCHDOG_S * 1000;
  cfg.idle_core_mask = 0;     // solo las tareas que se anotan
  cfg.trigger_panic = true;   // reinicia el ESP32
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
  esp_task_wdt_add(NULL);     // la tarea del loop (radio y web)
}

void contarArranque() {
  motivoReinicio = (uint8_t)esp_reset_reason();
  nvs.begin("nodo", false);
  arranques = (uint16_t)(nvs.getUShort("arranques", 0) + 1);
  nvs.putUShort("arranques", arranques);
  nvs.end();
}

void setup() {
  btStop();
  Serial.begin(115200);
  contarArranque();
  iniciarWatchdog();

  pinMode(PIN_M0, OUTPUT);
  pinMode(PIN_M1, OUTPUT);
  Serial2.begin(9600, SERIAL_8N1, RXD2, TXD2);

  char nombre[16];
  nombreEstacion(nombre, sizeof(nombre), ID_NODO);
  Log.printf("\n[NODO] %s | firmware " FIRMWARE_VERSION " | protocolo v3 | arranque #%u (%s)\n",
             nombre, (unsigned)arranques, textoReinicioCodigo(motivoReinicio));

  revisarE220();   // deja el modulo en modo transparente

  // Con los pines explicitos: la variante de un solo argumento reinicia el
  // puerto sin pines y, segun la version del core, puede ir a los de fabrica.
  sds.begin(&Serial1, RX_SDS, TX_SDS);
  delay(1000);   // el SDS011 recien encendido no atiende comandos de inmediato
  sds.sleep();   // arranca dormido: solo trabaja cuando el gateway lo pide
  dht.begin();

  iniciarWiFi();

  buzonOrden = xQueueCreate(1, sizeof(OrdenMedir));
  ultimaOrden = millis();
  ultimoContacto = millis();

  xTaskCreatePinnedToCore(TareaSensores, "sensores", 8192, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(TareaLED, "led", 2048, NULL, 1, NULL, 1);
}

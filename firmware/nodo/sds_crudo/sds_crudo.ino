/*
 * SDS011 EN CRUDO — sin librerias del SDS011, con OTA
 * ------------------------------------------------------------------
 * Muestra en una pagina web cada byte que llega del SDS011 por la UART,
 * en hexadecimal, y lo que se puede decodificar de ellos. Desde la misma
 * pagina se le pueden mandar ordenes al sensor (despertar, dormir, modo
 * activo / consulta, pedir una medicion) e invertir los pines RX/TX.
 *
 * Red Wi-Fi "pruebas_sensores" (clave "estacion02") -> http://192.168.4.1
 * La pagina se recarga sola cada 2 s. Todo tambien sale por el monitor
 * serie a 115200.
 * OTA: desde el IDE (puerto de red "sds-crudo" o 192.168.4.1), clave "nicOTA".
 *
 * Pines (los mismos que nodo.ino): SDS011 TX -> 33, SDS011 RX -> 32 | LED 2
 * Sin librerias externas.
 *
 * Que buscar en la pagina:
 *   - "Bytes recibidos" en 0       -> no llega nada: cable TX del SDS011 al
 *                                     pin 33, masa comun, alimentacion 5 V,
 *                                     o probar "Invertir pines".
 *   - Llegan bytes pero no tramas  -> velocidad o ruido: los bytes no forman
 *                                     AA C0 ... AB.
 *   - Llegan tramas AA C0          -> el sensor mide bien.
 *   - Las ordenes no devuelven AA C5 -> no le llega lo que manda el ESP32:
 *                                     cable del pin 32 a la RX del SDS011.
 *
 * Protocolo (Nova Fitness, UART 9600 8N1):
 *   Orden   (ESP32 -> sensor): AA B4 CMD D1..D12 FF FF CS AB  (19 bytes)
 *   Medicion (sensor -> ESP32): AA C0 PM25L PM25H PM10L PM10H ID1 ID2 CS AB
 *   Respuesta a una orden:      AA C5 CMD D1 D2 D3 ID1 ID2 CS AB
 */
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>

#define PIN_A   33   // RX del ESP32 <- TX del SDS011 (normal)
#define PIN_B   32   // TX del ESP32 -> RX del SDS011 (normal)
#define LED_PIN 2

const char* AP_NOMBRE = "pruebas_sensores";
const char* AP_CLAVE  = "estacion02";
const char* OTA_CLAVE = "nicOTA";

WebServer web(80);
bool pinesInvertidos = false;

// ---- Bytes crudos (los ultimos N, en un buffer circular) ----
const uint16_t N_CRUDO = 300;
uint8_t  crudo[N_CRUDO];
uint16_t crudoInicio = 0, crudoCant = 0;
uint32_t bytesTotales = 0, msUltimoByte = 0;

// ---- Decodificacion ----
uint8_t  trama[10];
uint8_t  nTrama = 0;
uint32_t tramasC0 = 0, tramasC5 = 0, erroresCS = 0;
float    pm25 = NAN, pm10 = NAN;
uint32_t msUltimaPM = 0;
char     ultimaC5[40] = "ninguna";

// ---- Registro de ordenes enviadas ----
String registro;

void anotar(const String& s) {
  Serial.println(s);
  registro = String(millis() / 1000) + " s: " + s + "\n" + registro;
  if (registro.length() > 1500) registro.remove(1500);
}

void abrirUART() {
  Serial1.end();
  const int rx = pinesInvertidos ? PIN_B : PIN_A;
  const int tx = pinesInvertidos ? PIN_A : PIN_B;
  Serial1.begin(9600, SERIAL_8N1, rx, tx);
  anotar("UART abierta: RX=" + String(rx) + " TX=" + String(tx) +
         (pinesInvertidos ? " (INVERTIDOS)" : " (normal)"));
}

void enviarOrden(uint8_t cmd, uint8_t d1, uint8_t d2, const char* nombre) {
  uint8_t c[19] = {0xAA, 0xB4, cmd, d1, d2};   // el resto en 0
  c[15] = 0xFF; c[16] = 0xFF;                  // a cualquier sensor
  uint8_t cs = 0;
  for (uint8_t i = 2; i <= 16; i++) cs += c[i];
  c[17] = cs;
  c[18] = 0xAB;
  Serial1.write(c, sizeof(c));
  Serial1.flush();
  String hex;
  for (uint8_t i = 0; i < sizeof(c); i++) {
    char b[4];
    snprintf(b, sizeof(b), "%02X ", c[i]);
    hex += b;
  }
  anotar(String("Enviado ") + nombre + ": " + hex);
}

void decodificar(uint8_t b) {
  if (nTrama == 0 && b != 0xAA) return;
  if (nTrama == 1 && b != 0xC0 && b != 0xC5) { nTrama = (b == 0xAA) ? 1 : 0; return; }
  trama[nTrama++] = b;
  if (nTrama < 10) return;
  nTrama = 0;
  uint8_t cs = 0;
  for (uint8_t i = 2; i <= 7; i++) cs += trama[i];
  if (trama[9] != 0xAB || cs != trama[8]) {
    erroresCS++;
    return;
  }
  if (trama[1] == 0xC0) {
    tramasC0++;
    pm25 = (trama[2] | (trama[3] << 8)) / 10.0f;
    pm10 = (trama[4] | (trama[5] << 8)) / 10.0f;
    msUltimaPM = millis();
    Serial.printf("[SDS011] PM2.5 %.1f | PM10 %.1f\n", pm25, pm10);
  } else {
    tramasC5++;
    snprintf(ultimaC5, sizeof(ultimaC5), "%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
             trama[0], trama[1], trama[2], trama[3], trama[4],
             trama[5], trama[6], trama[7], trama[8], trama[9]);
    anotar(String("Respuesta del sensor (C5): ") + ultimaC5);
  }
}

void leerUART() {
  while (Serial1.available()) {
    const uint8_t b = (uint8_t)Serial1.read();
    bytesTotales++;
    msUltimoByte = millis();
    crudo[(crudoInicio + crudoCant) % N_CRUDO] = b;
    if (crudoCant < N_CRUDO) crudoCant++;
    else crudoInicio = (crudoInicio + 1) % N_CRUDO;
    Serial.printf("%02X ", b);
    if (b == 0xAB) Serial.println();
    decodificar(b);
  }
  digitalWrite(LED_PIN, millis() - msUltimoByte < 50 && msUltimoByte ? HIGH : LOW);
}

String hace(uint32_t ms) {
  if (ms == 0) return "nunca";
  return "hace " + String((millis() - ms) / 1000) + " s";
}

void pagina() {
  String h;
  h.reserve(5000);
  h += "<!doctype html><html><head><meta charset=utf-8><meta http-equiv=refresh content=2>"
       "<meta name=viewport content='width=device-width,initial-scale=1'><title>SDS011 crudo</title>"
       "<style>body{font-family:sans-serif;margin:10px;max-width:700px}td{padding:3px 6px;border-bottom:1px solid #ddd}"
       "pre{background:#f4f4f4;padding:6px;white-space:pre-wrap;word-break:break-all;font-size:13px}"
       "a.b{display:inline-block;margin:3px;padding:6px 8px;background:#eee;border:1px solid #bbb;"
       "border-radius:4px;color:#000;text-decoration:none}</style></head><body><h2>SDS011 en crudo</h2><table>";
  h += "<tr><td>Pines</td><td>" + String(pinesInvertidos ? "INVERTIDOS (RX 32, TX 33)" : "normal (RX 33, TX 32)") + "</td></tr>";
  h += "<tr><td>Bytes recibidos</td><td><b>" + String(bytesTotales) + "</b> (último " + hace(msUltimoByte) + ")</td></tr>";
  h += "<tr><td>Tramas de medición (C0)</td><td>" + String(tramasC0) + "</td></tr>";
  h += "<tr><td>Respuestas a órdenes (C5)</td><td>" + String(tramasC5) + "</td></tr>";
  h += "<tr><td>Tramas con error</td><td>" + String(erroresCS) + "</td></tr>";
  h += "<tr><td>PM2.5 / PM10</td><td>" +
       (isnan(pm25) ? String("sin dato") : String(pm25, 1) + " / " + String(pm10, 1) + " µg/m³") +
       " (" + hace(msUltimaPM) + ")</td></tr>";
  h += "<tr><td>Última respuesta C5</td><td>" + String(ultimaC5) + "</td></tr>";
  h += "<tr><td>Encendido</td><td>hace " + String(millis() / 1000) + " s</td></tr></table>";

  h += "<p><a class=b href='/o?c=despertar'>Despertar</a><a class=b href='/o?c=dormir'>Dormir</a>"
       "<a class=b href='/o?c=activo'>Modo activo</a><a class=b href='/o?c=consulta'>Modo consulta</a>"
       "<a class=b href='/o?c=medir'>Pedir medición</a><a class=b href='/o?c=pines'>Invertir pines</a>"
       "<a class=b href='/o?c=limpiar'>Limpiar</a></p>";

  h += "<h3>Últimos bytes recibidos (hex, el más nuevo al final)</h3><pre>";
  if (crudoCant == 0) h += "(nada)";
  for (uint16_t i = 0; i < crudoCant; i++) {
    const uint8_t b = crudo[(crudoInicio + i) % N_CRUDO];
    char x[4];
    snprintf(x, sizeof(x), "%02X ", b);
    if (b == 0xAA && i > 0) h += "\n";
    h += x;
  }
  h += "</pre><h3>Órdenes y respuestas</h3><pre>";
  h += registro.length() ? registro : String("(nada)");
  h += "</pre></body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void orden() {
  const String c = web.arg("c");
  if (c == "despertar")     enviarOrden(0x06, 1, 1, "despertar");
  else if (c == "dormir")   enviarOrden(0x06, 1, 0, "dormir");
  else if (c == "activo")   enviarOrden(0x02, 1, 0, "modo activo");
  else if (c == "consulta") enviarOrden(0x02, 1, 1, "modo consulta");
  else if (c == "medir")    enviarOrden(0x04, 0, 0, "pedir medicion");
  else if (c == "pines")    { pinesInvertidos = !pinesInvertidos; abrirUART(); }
  else if (c == "limpiar") {
    crudoCant = crudoInicio = 0;
    bytesTotales = tramasC0 = tramasC5 = erroresCS = 0;
    registro = "";
  }
  web.sendHeader("Location", "/");
  web.send(303);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_NOMBRE, AP_CLAVE);
  // Potencia baja: alcanza a ~5 m. Si no se ve la red, subir a WIFI_POWER_5dBm.
  WiFi.setTxPower(WIFI_POWER_2dBm);
  web.on("/", pagina);
  web.on("/o", orden);
  web.begin();

  ArduinoOTA.setHostname("sds-crudo");
  ArduinoOTA.setPassword(OTA_CLAVE);
  ArduinoOTA.begin();

  abrirUART();
  delay(1000);   // el SDS011 recien encendido no atiende ordenes de inmediato
  // Por si quedo dormido o en modo consulta de un firmware anterior:
  enviarOrden(0x06, 1, 1, "despertar");
  delay(300);
  enviarOrden(0x02, 1, 0, "modo activo");
  Serial.printf("\n[SDS crudo] Red \"%s\" -> http://%s\n", AP_NOMBRE, WiFi.softAPIP().toString().c_str());
}

void loop() {
  ArduinoOTA.handle();
  leerUART();
  web.handleClient();
  delay(2);
}

/*
 * PRUEBA DE SENSORES — rudimentaria, sin LoRa, con OTA
 * ------------------------------------------------------------------
 * Lee el SDS011 (PM2.5 / PM10) y el DHT21 (T / HR) todo el tiempo y los
 * muestra en una pagina web. El SDS011 queda despierto (ventilador y
 * laser encendidos) mientras el ESP32 este prendido.
 *
 * Conectar la notebook a la red Wi-Fi "pruebas_sensores" (clave
 * "estacion02") y abrir http://192.168.4.1 (se actualiza cada 2 s).
 * Las lecturas tambien salen por el monitor serie a 115200.
 * OTA: desde el IDE de Arduino (puerto de red "pruebas-sensores" o
 * 192.168.4.1), clave "nicOTA".
 *
 * Pines (los mismos que nodo.ino): SDS011 (TX->33, RX->32) | DHT21 (4) | LED (2)
 * Librerias: "SDS011 sensor Library" (ricki-z), "DHT sensor library"
 *            (Adafruit) y su dependencia "Adafruit Unified Sensor".
 * LED: destella con cada lectura del SDS011.
 */
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include "DHT.h"
#include <SDS011.h>

#define RX_SDS 33  // TX del SDS011
#define TX_SDS 32  // RX del SDS011
#define DHTPIN 4
#define DHTTYPE DHT21
#define LED_PIN 2

const char* AP_NOMBRE = "pruebas_sensores";
const char* AP_CLAVE = "estacion02";
const char* OTA_CLAVE = "nicOTA";
const uint32_t INTERVALO_DHT_MS = 2500;  // el DHT21 pide 2 s entre lecturas

DHT dht(DHTPIN, DHTTYPE);
SDS011 sds;
WebServer web(80);

float pm25 = NAN, pm10 = NAN, temperatura = NAN, humedad = NAN;
uint32_t msPM = 0, msTH = 0, ultimoDHT = 0;
uint32_t lecturasPM = 0, lecturasTH = 0, fallasTH = 0;

void leerSensores() {
  float a, b;
  if (sds.read(&a, &b) == 0) {
    pm25 = a;
    pm10 = b;
    msPM = millis();
    lecturasPM++;
    digitalWrite(LED_PIN, HIGH);
    Serial.printf("[SDS011] PM2.5 %.1f | PM10 %.1f ug/m3\n", pm25, pm10);
  }
  if (millis() - msPM > 50) digitalWrite(LED_PIN, LOW);

  if (millis() - ultimoDHT >= INTERVALO_DHT_MS) {
    ultimoDHT = millis();
    float t = dht.readTemperature();
    float h = dht.readHumidity();
    if (isnan(t) || isnan(h)) {
      fallasTH++;
      Serial.println("[DHT21] Sin lectura");
    } else {
      temperatura = t;
      humedad = h;
      msTH = millis();
      lecturasTH++;
      Serial.printf("[DHT21] T %.1f C | HR %.0f %%\n", temperatura, humedad);
    }
  }
}

String valor(float x, int decimales) {
  return isnan(x) ? String("<b style='color:#b00'>sin dato</b>") : String(x, decimales);
}

String hace(uint32_t ms) {
  if (ms == 0) return "nunca";
  return "hace " + String((millis() - ms) / 1000) + " s";
}

void pagina() {
  String h = "<!doctype html><html><head><meta charset=utf-8>"
             "<meta http-equiv=refresh content=2>"
             "<meta name=viewport content='width=device-width,initial-scale=1'>"
             "<title>Prueba de sensores</title>"
             "<style>body{font-family:sans-serif;margin:12px;max-width:600px}"
             "td{padding:6px;border-bottom:1px solid #ddd}td:nth-child(2){font-size:1.5em;font-weight:bold}"
             "small{color:#777}</style></head><body><h1>Prueba de sensores</h1><table>";
  h += "<tr><td>PM2.5</td><td>" + valor(pm25, 1) + " µg/m³</td><td><small>" + hace(msPM) + "</small></td></tr>";
  h += "<tr><td>PM10</td><td>" + valor(pm10, 1) + " µg/m³</td><td></td></tr>";
  h += "<tr><td>Temperatura</td><td>" + valor(temperatura, 1) + " °C</td><td><small>" + hace(msTH) + "</small></td></tr>";
  h += "<tr><td>Humedad</td><td>" + valor(humedad, 0) + " %</td><td></td></tr>";
  h += "</table><p><small>Lecturas SDS011: " + String(lecturasPM) + " | DHT21 ok / fallas: " + String(lecturasTH) + " / " + String(fallasTH) + " | encendido hace " + String(millis() / 1000) + " s</small></p></body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);

  sds.begin(&Serial1, RX_SDS, TX_SDS);
  delay(1000);   // el SDS011 recien encendido no atiende comandos de inmediato
  sds.wakeup();  // por si quedo dormido de un firmware anterior
  dht.begin();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_NOMBRE, AP_CLAVE);
  // Potencia al minimo util: alcanza para la notebook/celular a ~5 m y baja
  // los picos de corriente del Wi-Fi. El ESP32 no tiene 1 dBm: los valores
  // posibles mas bajos son 2 dBm (este) y -1 dBm (WIFI_POWER_MINUS_1dBm,
  // solo un par de metros). Si no se ve la red, subir a WIFI_POWER_5dBm.
  WiFi.setTxPower(WIFI_POWER_2dBm);
  web.on("/", pagina);
  web.begin();

  ArduinoOTA.setHostname("pruebas-sensores");
  ArduinoOTA.setPassword(OTA_CLAVE);
  ArduinoOTA.begin();
  Serial.printf("\n[PRUEBA] Red \"%s\" -> http://%s\n", AP_NOMBRE, WiFi.softAPIP().toString().c_str());
}

void loop() {
  ArduinoOTA.handle();
  leerSensores();
  web.handleClient();
  delay(5);
}

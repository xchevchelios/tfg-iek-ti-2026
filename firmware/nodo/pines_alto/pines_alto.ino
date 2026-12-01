/*
 * PINES 32 Y 33 EN ALTO / BAJO — con pagina web y OTA
 * ------------------------------------------------------------------
 * Los pines 32 y 33 son salidas. Arrancan en ALTO (3,3 V) y desde la
 * pagina web se pone cada uno en ALTO o BAJO. Sirve para medir con el
 * multimetro, contra GND, que la tension llega hasta el conector del
 * SDS011 y que cada cable va al pin que corresponde.
 *
 * OJO: desconectar el SDS011 antes de medir. El pin 33 normalmente
 * recibe la salida TX del sensor: si los dos manejan la misma linea, se
 * pueden dañar.
 *
 * Red Wi-Fi "pruebas_sensores" (clave "estacion02") -> http://192.168.4.1
 * OTA: desde el IDE (puerto de red "pines-alto" o 192.168.4.1), clave "nicOTA".
 */
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>

const char* AP_NOMBRE = "pruebas_sensores";
const char* AP_CLAVE  = "estacion02";
const char* OTA_CLAVE = "nicOTA";

WebServer web(80);
bool alto32 = true;
bool alto33 = true;

void aplicar() {
  digitalWrite(32, alto32 ? HIGH : LOW);
  digitalWrite(33, alto33 ? HIGH : LOW);
  Serial.printf("[PINES] 32 %s | 33 %s\n", alto32 ? "ALTO" : "BAJO", alto33 ? "ALTO" : "BAJO");
}

String filaPin(int pin, bool alto) {
  String p = String(pin);
  return "<tr><td>GPIO " + p + "</td><td class=" + String(alto ? "a" : "b") + ">" +
         String(alto ? "ALTO (3,3 V)" : "BAJO (0 V)") + "</td><td>"
         "<a href='/p?pin=" + p + "&v=1'>Alto</a><a href='/p?pin=" + p + "&v=0'>Bajo</a></td></tr>";
}

void pagina() {
  String h = "<!doctype html><html><head><meta charset=utf-8>"
             "<meta name=viewport content='width=device-width,initial-scale=1'><title>Pines 32 y 33</title>"
             "<style>body{font-family:sans-serif;margin:12px;max-width:500px}"
             "td{padding:8px;border-bottom:1px solid #ddd;font-size:1.1em}"
             ".a{color:#070;font-weight:bold}.b{color:#b00;font-weight:bold}"
             "a{display:inline-block;margin:3px;padding:8px 12px;background:#eee;border:1px solid #bbb;"
             "border-radius:4px;color:#000;text-decoration:none}</style></head><body>"
             "<h2>Pines 32 y 33</h2><table>";
  h += filaPin(32, alto32);
  h += filaPin(33, alto33);
  h += "</table><p><a href='/p?pin=todos&v=1'>Los dos en alto</a><a href='/p?pin=todos&v=0'>Los dos en bajo</a></p>"
       "<p><small>Desconectar el SDS011 antes de medir.</small></p></body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void cambiar() {
  const String pin = web.arg("pin");
  const bool alto = web.arg("v") == "1";
  if (pin == "32" || pin == "todos") alto32 = alto;
  if (pin == "33" || pin == "todos") alto33 = alto;
  aplicar();
  web.sendHeader("Location", "/");
  web.send(303);
}

void setup() {
  Serial.begin(115200);

  pinMode(32, OUTPUT);
  pinMode(33, OUTPUT);
  aplicar();   // arrancan los dos en ALTO

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_NOMBRE, AP_CLAVE);
  // Potencia baja: alcanza a ~5 m. Si no se ve la red, subir a WIFI_POWER_5dBm.
  WiFi.setTxPower(WIFI_POWER_2dBm);

  web.on("/", pagina);
  web.on("/p", cambiar);
  web.begin();

  ArduinoOTA.setHostname("pines-alto");
  ArduinoOTA.setPassword(OTA_CLAVE);
  ArduinoOTA.begin();

  Serial.printf("[PINES] Pagina en http://%s\n", WiFi.softAPIP().toString().c_str());
}

void loop() {
  ArduinoOTA.handle();
  web.handleClient();
  delay(2);
}

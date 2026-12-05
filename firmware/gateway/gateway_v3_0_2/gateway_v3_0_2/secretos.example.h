// Credenciales del gateway. Copiar este archivo como secretos.h, en esta
// misma carpeta, y completarlo. secretos.h esta en .gitignore: las
// credenciales no tienen que llegar al repositorio.

// ---- MODO WI-FI ----
// 1 = red institucional WPA2-Enterprise (correo + contraseña)
// 0 = red comun con SSID y clave (casa, hotspot del celular)
#define WIFI_USAR_EAP 1

// ---- WPA2-Enterprise (PEAP) ----
#define EAP_SSID      "Bloque H"
#define EAP_ANONIMO   "usuario@fpuna.edu.py"   // identidad externa; el mismo correo
#define EAP_IDENTIDAD "usuario@fpuna.edu.py"
#define EAP_CLAVE     "contraseña de la cuenta"

// ---- SSID + clave (WPA2-PSK) ----
#define PSK_SSID      "nombre de la red"
#define PSK_CLAVE     "clave de la red"

// ---- Broker MQTT ----
#define MQTT_USUARIO  "usuario_mqtt"
#define MQTT_CLAVE    "clave_mqtt"

// ---- OTA local (subir firmware por Wi-Fi desde el IDE de Arduino) ----
#define OTA_CLAVE     "clave_para_subir_por_wifi"

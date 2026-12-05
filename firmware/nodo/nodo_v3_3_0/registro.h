/*
 * registro.h — monitor serie de la estacion, visible desde la pagina web.
 *
 * `Log` se usa igual que `Serial` (print, println, printf): escribe en el
 * puerto serie como siempre y ademas guarda el texto en un buffer circular
 * que la pagina muestra en http://192.168.4.1/log. Si se llena, se pisan las
 * lineas mas viejas. Lo pueden usar los dos nucleos a la vez.
 */
#ifndef REGISTRO_H
#define REGISTRO_H

#include <Arduino.h>

class Registro : public Print {
 public:
  static const size_t TAM = 8192;

  size_t write(uint8_t c) override {
    Serial.write(c);
    portENTER_CRITICAL(&mux_);
    meter(c);
    portEXIT_CRITICAL(&mux_);
    return 1;
  }

  size_t write(const uint8_t* datos, size_t n) override {
    Serial.write(datos, n);
    portENTER_CRITICAL(&mux_);
    for (size_t i = 0; i < n; i++) meter(datos[i]);
    portEXIT_CRITICAL(&mux_);
    return n;
  }

  // Copia todo el historial, del mas viejo al mas nuevo.
  String texto() {
    String s;
    s.reserve(TAM + 64);
    // malloc no se puede llamar dentro de la seccion critica.
    char* tmp = (char*)malloc(TAM + 1);
    if (!tmp) return String("(sin memoria)");
    portENTER_CRITICAL(&mux_);
    const bool lleno = lleno_;
    const size_t n = lleno ? TAM : pos_;
    const size_t desde = lleno ? pos_ : 0;
    for (size_t i = 0; i < n; i++) tmp[i] = buf_[(desde + i) % TAM];
    tmp[n] = 0;
    portEXIT_CRITICAL(&mux_);
    if (lleno) s += "(... lo anterior se borro)\n";
    s += tmp;
    free(tmp);
    return s;
  }

 private:
  void meter(uint8_t c) {
    buf_[pos_++] = (char)c;
    if (pos_ == TAM) { pos_ = 0; lleno_ = true; }
  }

  char buf_[TAM];
  size_t pos_ = 0;
  bool lleno_ = false;
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

#endif

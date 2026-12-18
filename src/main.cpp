/*
 * main.cpp: demonstracao do depurador web.
 *
 * O depurador nao precisa de nada aqui: "lib_deps = webdbg" no platformio.ini o liga sozinho.
 * Os DBG_TRACE()/DBG_POINT() do demo.c sao opcionais (rastro e ponto de parada no meio de uma funcao).
 */
#include <Arduino.h>
#include "demo.h"

void setup()
{
    Serial.begin(115200);
    demo_start();
}

void loop()
{
    delay(1000);
}

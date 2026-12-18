/*
 * main.cpp: liga o depurador web e a demonstracao.
 *
 * Para usar o depurador num projeto seu: copie lib/webdbg, chame webdbg_start() no setup()
 * e use DBG_TRACE() / DBG_POINT("nome") onde quiser acompanhar.
 */
#include <Arduino.h>
#include "demo.h"
#include "webdbg.h"

void setup()
{
    Serial.begin(115200);
    webdbg_start();
    demo_start();
}

void loop()
{
    DBG_TRACE();
    delay(1000);
}

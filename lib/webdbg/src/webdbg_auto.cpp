/*
 * webdbg_auto.cpp: partida automatica, sem nenhuma linha no codigo do projeto.
 *
 * Quando "webdbg" esta no lib_deps, o extra_script.py compila isto com WEBDBG_AUTO=1 e passa ao linker
 * --wrap=initArduino e --wrap=WebServer::begin. O linker troca as chamadas a essas funcoes pelas
 * __wrap_* daqui, que chamam a original (__real_*) e depois fazem a parte do depurador:
 *   - initArduino(): roda no app_main do Arduino, antes do setup(); daqui sobe a tarefa que espera o
 *     Wi-Fi e inicia o depurador;
 *   - WebServer::begin(): pendura o portal cativo no servidor web do proprio projeto (as rotas de teste
 *     de conexao dos celulares/PCs redirecionam para o depurador).
 * Sem o lib_deps nada disto e compilado e o linker nao recebe os --wrap.
 */
#if WEBDBG_AUTO

#include <WebServer.h>
#include "webdbg_priv.h"

extern "C" {
void __real_initArduino(void);
void __wrap_initArduino(void);
/* metodos de C++: o "this" vai como primeiro argumento */
void __real__ZN9WebServer5beginEv(WebServer *self);
void __wrap__ZN9WebServer5beginEv(WebServer *self);
void __real__ZN9WebServer5beginEt(WebServer *self, uint16_t port);
void __wrap__ZN9WebServer5beginEt(WebServer *self, uint16_t port);
}

void __wrap_initArduino(void)
{
    __real_initArduino();
    webdbg_autostart();
}

void __wrap__ZN9WebServer5beginEv(WebServer *self)
{
    __real__ZN9WebServer5beginEv(self);
    webdbg_captive_attach(*self);
}

void __wrap__ZN9WebServer5beginEt(WebServer *self, uint16_t port)
{
    __real__ZN9WebServer5beginEt(self, port);
    webdbg_captive_attach(*self);
}

#endif

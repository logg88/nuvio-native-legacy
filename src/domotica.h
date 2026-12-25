#ifndef NV_DOMOTICA_H
#define NV_DOMOTICA_H
#include <SDL2/SDL.h>

void domotica_iniciar(void);
void domotica_encerrar(void);
void domotica_evento(const SDL_Event *e);
void domotica_atualizar(float dt, Uint32 agora);
void domotica_desenhar(Uint32 agora);
int  domotica_quer_sair(void);
int  domotica_pediu_relogio(void);

// Panel over the running video, opened by the Domotica button of the player.
void domotica_painel_abrir(void);
int  domotica_painel_aberto(void);
void domotica_painel_fechar(void);
void domotica_painel_evento(const SDL_Event *e);
void domotica_painel_atualizar(float dt, Uint32 agora);
void domotica_painel_desenhar(void);

void domotica_notify_atualizar(Uint32 agora);
void domotica_notify_desenhar(Uint32 agora);
int  domotica_notify_evento(const SDL_Event *e);

#endif

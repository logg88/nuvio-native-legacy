// Domotica panel in the player: keys, commands and focus across refreshes.
// Includes the module; the network is replaced by a queue the test controls.
#include "../src/domotica.c"
static Uint32 relogio = 1000;
static char pedidos[32][320];
static volatile int nPedidos;
static const char *corpo;
static int falhas, playerVivo = 1;
#define CONFERE(c) do { if (!(c)) { printf("FALHA linha %d: %s\n", __LINE__, #c); falhas++; } } while (0)

const char *ajustes_domotica_url(void) { return "http://t"; }
int ajustes_animacoes_reduzidas(void) { return 1; }
const char *i18n(const char *s) { return s; }
int gfx_icone_existe(const char *n) { (void)n; return 1; }
float gfx_escala_ui(void) { return 1.0f; }
int player_aberto(void) { return playerVivo; }
int player_mini_ativo(void) { return 0; }
int player_retido(void) { return 0; }
void rede_resposta_limpar(RedeResposta *r) { (void)r; }
int rede_pedir(const RedePedido *p, RedeResposta *r) {
  snprintf(pedidos[nPedidos % 32], 320, "%s", p->url);
  r->erro = REDE_OK; r->status = 200; r->corpo = (char *)corpo; r->n_corpo = strlen(corpo);
  nPedidos++;
  return 1;
}
Uint32 SDL_GetTicks(void) { return relogio; }

static void assentar(void) {             // waits for the worker, then one frame
  int i, livre = 0;
  for (i = 0; i < 2000 && !livre; i++) {
    SDL_LockMutex(mtx()); livre = !gInFlight; SDL_UnlockMutex(mtx());
    if (!livre) SDL_Delay(1);
  }
  CONFERE(livre);
  domotica_painel_atualizar(0.016f, relogio);
}
static void tecla(int tipo, SDL_Keycode k, int rep) {
  SDL_Event e; memset(&e, 0, sizeof e);
  e.type = tipo; e.key.keysym.sym = k; e.key.repeat = rep;
  domotica_painel_evento(&e);
}
static void toque(SDL_Keycode k) { tecla(SDL_KEYDOWN, k, 0); tecla(SDL_KEYUP, k, 0); }
static const DomTile *focado(void) { return dpFoco >= 0 ? &dpTiles[dpItens[dpFoco].src] : NULL; }

int main(void) {
  corpo = "GRID|4\nTEXT|Sala|0|0|4|1\nINFO|Temp|21|thermometer|1|0|1|1|1|#ffffff\n"
          "BTN|0|Luce|OFF|lightbulb|0|1|1|1|1|#ffffff\nBTN|1|Presa|ON|plug|1|2|1|1|1|#ffffff\n"
          "INFO|Fuori|6|thermometer|1|0|2|4|1|#ffffff\n";
  domotica_painel_abrir();
  CONFERE(domotica_painel_aberto());
  assentar();
  CONFERE(nPedidos == 1 && !strcmp(pedidos[0], "http://t/stato"));
  CONFERE(dpN == 5 && focado() && !strcmp(focado()->label, "Luce"));   // first button

  // The OK that opened the panel is still held: no command, with or without repeat.
  tecla(SDL_KEYDOWN, SDLK_RETURN, 1); tecla(SDL_KEYDOWN, SDLK_RETURN, 0);
  tecla(SDL_KEYUP, SDLK_RETURN, 0);
  CONFERE(nPedidos == 1);
  // A real press sends one command, holding it does not send another.
  tecla(SDL_KEYDOWN, SDLK_RETURN, 0); assentar();
  tecla(SDL_KEYDOWN, SDLK_RETURN, 0); tecla(SDL_KEYDOWN, SDLK_RETURN, 1); assentar();
  CONFERE(nPedidos == 2 && !strcmp(pedidos[1], "http://t/premi/0"));
  tecla(SDL_KEYUP, SDLK_RETURN, 0);

  // Read-only values take the focus but OK on them sends nothing.
  toque(SDLK_LEFT);  CONFERE(!strcmp(focado()->label, "Temp"));
  toque(SDLK_RETURN); assentar(); CONFERE(nPedidos == 2);
  toque(SDLK_DOWN);  CONFERE(!strcmp(focado()->label, "Presa"));
  toque(SDLK_DOWN);  CONFERE(!strcmp(focado()->label, "Fuori"));
  toque(SDLK_DOWN);  CONFERE(!strcmp(focado()->label, "Fuori") && domotica_painel_aberto());
  toque(SDLK_UP);    CONFERE(!strcmp(focado()->label, "Presa"));

  // Refresh after 2 s: an item above disappears, the focus stays on "Presa".
  corpo = "GRID|4\nBTN|0|Luce|ON|lightbulb|1|1|1|1|1|#ffffff\nBTN|1|Presa|OFF|plug|0|2|1|1|1|#ffffff\n";
  relogio += 2100; domotica_painel_atualizar(0.016f, relogio); assentar();
  CONFERE(nPedidos == 3 && dpN == 2 && focado() && focado()->btnId == 1);
  toque(SDLK_RETURN); assentar();
  CONFERE(nPedidos == 4 && !strcmp(pedidos[3], "http://t/premi/1"));

  toque(SDLK_ESCAPE); CONFERE(!domotica_painel_aberto());
  relogio += 5000; domotica_painel_atualizar(0.016f, relogio);
  CONFERE(nPedidos == 4);                                   // closed: no polling
  domotica_painel_abrir(); assentar(); playerVivo = 0;
  domotica_painel_atualizar(0.016f, relogio);
  CONFERE(!domotica_painel_aberto());                       // goes away with the player
  printf(falhas ? "domotica_painel: %d falhas\n" : "domotica_painel: ok\n", falhas);
  return falhas != 0;
}

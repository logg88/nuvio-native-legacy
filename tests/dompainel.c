// Domotica panel in the player: two-column reflow and D-pad steps (dompainel.h).
#include "dompainel.h"
#include <stdio.h>
static int falhas;
#define CONFERE(c) do { if (!(c)) { printf("FALHA linha %d: %s\n", __LINE__, #c); falhas++; } } while (0)
int main(void) {
  DomPainelItem o[16];
  float h;
  // TEXT, 2 buttons, HLINE before TEXT (dropped), TEXT, info, wide info, VLINE, button
  DomPainelEnt e[] = { {DP_TEXT,1},{DP_BTN,0},{DP_BTN,0},{DP_HLINE,1},{DP_TEXT,1},
                       {DP_INFO,0},{DP_INFO,1},{DP_VLINE,0},{DP_BTN,0} };
  int n = dompainel_montar(e, 9, 740.0f, o, &h), i;
  CONFERE(n == 7);
  CONFERE(o[1].x == 0.0f && o[2].x == 377.0f && o[1].y == o[2].y && o[1].w == 363.0f);
  CONFERE(o[3].kind == DP_TEXT && o[3].y == o[1].y + DP_TILE_H + DP_GAP);
  CONFERE(o[5].w == 740.0f && o[5].y == o[4].y + DP_TILE_H + DP_GAP);   // wide starts a row
  CONFERE(h == o[6].y + DP_TILE_H);
  for (i = 0; i < n; i++) CONFERE(o[i].x >= 0.0f && o[i].x + o[i].w <= 740.0f);
  // D-pad: across, over a heading, to read-only cards and to both edges.
  CONFERE(dompainel_vizinho(o, n, 1, 1, 0) == 2);
  CONFERE(dompainel_vizinho(o, n, 2, -1, 0) == 1);
  CONFERE(dompainel_vizinho(o, n, 1, -1, 0) == -1);
  CONFERE(dompainel_vizinho(o, n, 2, 0, 1) == 4);
  CONFERE(dompainel_vizinho(o, n, 4, 0, 1) == 5);
  CONFERE(dompainel_vizinho(o, n, 5, 0, 1) == 6);
  CONFERE(dompainel_vizinho(o, n, 6, 0, 1) == -1);
  CONFERE(dompainel_vizinho(o, n, 4, 0, -1) == 1);
  CONFERE(dompainel_vizinho(o, n, 1, 0, -1) == -1);
  // A HLINE between cards stays; at the ends it goes. Empty list is safe.
  { DomPainelEnt f[] = { {DP_HLINE,1},{DP_BTN,0},{DP_HLINE,1},{DP_BTN,0},{DP_HLINE,1} };
    CONFERE(dompainel_montar(f, 5, 740.0f, o, &h) == 3 && o[1].kind == DP_HLINE && o[2].x == 0.0f); }
  CONFERE(dompainel_montar(e, 0, 740.0f, o, &h) == 0 && h == 0.0f);
  CONFERE(dompainel_vizinho(o, 0, -1, 0, 1) == -1);
  printf(falhas ? "dompainel: %d falhas\n" : "dompainel: ok\n", falhas);
  return falhas != 0;
}

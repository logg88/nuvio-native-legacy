// Layout and D-pad steps of the Domotica panel inside the player (domotica.c).
//
// The web grid (2..6 columns) does not fit an 820 px island: the panel reflows
// the same items, in the same order, into two columns. Pure functions, no
// drawing and no state, so tests/dompainel.c can check them alone.
#ifndef NV_DOMPAINEL_H
#define NV_DOMPAINEL_H
#include <math.h>

#define DP_TILE_H  128.0f
#define DP_GAP     14.0f
#define DP_SEC_H   42.0f
#define DP_FIO_H   2.0f

enum { DP_INFO = 0, DP_BTN = 1, DP_TEXT = 2, DP_HLINE = 3, DP_VLINE = 4 }; // = DOM_KIND_*

typedef struct { int kind, wide; } DomPainelEnt;
typedef struct { int src, kind; float x, y, w, h; } DomPainelItem;

static inline int dompainel_cartao(int kind) { return kind == DP_INFO || kind == DP_BTN; }

// Fills `out` (room for n) and returns how many items were placed; *alt = height.
// VLINE makes no sense once the columns change. A HLINE touching a TEXT is
// dropped because the section heading already draws its own line.
static inline int dompainel_montar(const DomPainelEnt *e, int n, float larg,
                                   DomPainelItem *out, float *alt) {
  float y = 0.0f, meia = (larg - DP_GAP) * 0.5f;
  int i, col = 0, m = 0;
  for (i = 0; i < n; i++) {
    int k = e[i].kind;
    if (k == DP_VLINE) continue;
    if (k == DP_HLINE) {
      int j = i + 1;
      while (j < n && e[j].kind == DP_VLINE) j++;
      if (!m || j >= n || e[j].kind == DP_TEXT || e[j].kind == DP_HLINE || out[m - 1].kind == DP_TEXT) continue;
    }
    if (col && (!dompainel_cartao(k) || e[i].wide)) { col = 0; y += DP_TILE_H + DP_GAP; }
    out[m].src = i;
    out[m].kind = k;
    out[m].x = col ? meia + DP_GAP : 0.0f;
    out[m].y = y;
    out[m].w = (dompainel_cartao(k) && !e[i].wide) ? meia : larg;
    out[m].h = k == DP_TEXT ? DP_SEC_H : k == DP_HLINE ? DP_FIO_H : DP_TILE_H;
    if (dompainel_cartao(k) && !e[i].wide && !col) col = 1;
    else { col = 0; y += out[m].h + DP_GAP; }
    m++;
  }
  *alt = m ? out[m - 1].y + out[m - 1].h : 0.0f;
  return m;
}

// Next card from `cur` in direction (dx, dy); -1 = edge. Read-only cards take
// the focus too: it is the only way a D-pad can scroll to them.
static inline int dompainel_vizinho(const DomPainelItem *it, int n, int cur, int dx, int dy) {
  int i, best = -1;
  float cx, bestY = 0.0f, bestX = 0.0f;
  if (cur < 0 || cur >= n) return -1;
  cx = it[cur].x + it[cur].w * 0.5f;
  for (i = 0; i < n; i++) {
    float d = fabsf(it[i].x + it[i].w * 0.5f - cx), v = fabsf(it[i].y - it[cur].y);
    if (i == cur || !dompainel_cartao(it[i].kind)) continue;
    if (dx) {
      if (v > 0.5f || (it[i].x - it[cur].x) * (float)dx <= 0.0f) continue;
    } else if ((it[i].y - it[cur].y) * (float)dy <= 0.5f) continue;
    if (best < 0 || v < bestY - 0.5f || (v < bestY + 0.5f && d < bestX - 0.5f)) { best = i; bestY = v; bestX = d; }
  }
  return best;
}
#endif

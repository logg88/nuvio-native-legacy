// Tela de Domotica (Home Assistant via jack-assistant plain-text HTTP proxy).
#include "domotica.h"
#include "ajustes.h"
#include "rede.h"
#include "gfx.h"
#include "text.h"
#include "layout.h"
#include "anim.h"
#include "menu.h"
#include "ilha.h"
#include "ponteiro.h"
#include "idioma.h"
#include "dompainel.h"
#include "escala.h"
#include "plrilha.h"
#include "player.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOM_TILE_MAX        48
#define DOM_COLS_DEF        4
#define DOM_COLS_MIN        2
#define DOM_COLS_MAX        6
#define DOM_TIMEOUT_MS      3000u
#define DOM_REFRESH_MS      2000u
#define DOM_TILE_H          128.0f
#define DOM_GAP             14.0f

enum {
  DOM_KIND_INFO = 0,
  DOM_KIND_BTN = 1,
  DOM_KIND_TEXT = 2,
  DOM_KIND_HLINE = 3,
  DOM_KIND_VLINE = 4
};

typedef struct {
  int  kind;
  int  btnId;
  int  active;
  int  col, row;
  int  colSpan, rowSpan;
  char label[96];
  char value[96];   // value (INFO) or state (BTN: ON/OFF/ATTIVA)
  char icon[48];
  char iconColor[16];
  char localAsset[64];
  char iconUrl[280];
} DomTile;

typedef struct {
  uint64_t gen;
  int      isPress;
  int      btnId;
  char     baseUrl[256];
  char     url[320];
} DomReq;

static pthread_once_t gMtxOnce = PTHREAD_ONCE_INIT;
static SDL_mutex     *gMtx = NULL;

static uint64_t gGen = 0;
static int      gInFlight = 0;      // 0 = idle, 1 = poll /stato, 2 = command /premi/<id>
static int      gPressedId = -1;
static int      gHasData = 0;
static int      gPendingErrToast = 0;
static Uint32   gLastDoneMs = 0;
static int      gNeedInitial = 0;
static int      gGridCols = DOM_COLS_DEF;
static DomTile  gTiles[DOM_TILE_MAX];
static int      gNTiles = 0;
static char     gErrMsg[160];

static int   gFoco = -1;            // index into gTiles of currently focused BTN tile
static int   gSair = 0;
static int   gPediuRelogio = 0;
static float gScrollY = 0.0f;
static float gAnimFoco[DOM_TILE_MAX];
static float gGridTop = 158.0f;
static float gGridVisH = 840.0f;

static void initMtx(void) { gMtx = SDL_CreateMutex(); }
static SDL_mutex *mtx(void) { pthread_once(&gMtxOnce, initMtx); return gMtx; }

static void trimCopy(char *dst, size_t cap, const char *src, size_t len) {
  size_t start = 0, end = len;
  if (!dst || !cap) return;
  while (start < end && (src[start] == ' ' || src[start] == '\t' || src[start] == '\r')) start++;
  while (end > start && (src[end - 1] == ' ' || src[end - 1] == '\t' || src[end - 1] == '\r')) end--;
  size_t n = end - start;
  if (n >= cap) n = cap - 1;
  if (n > 0) memcpy(dst, src + start, n);
  dst[n] = 0;
}

static int eqNoCase(const char *s, const char *target) {
  while (*s && *target) {
    char a = *s++;
    char b = *target++;
    if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
    if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
    if (a != b) return 0;
  }
  return *s == 0 && *target == 0;
}

static int splitFields(const char *line, const char *lineEnd,
                       const char **starts, size_t *lens, int maxFields) {
  int n = 0;
  const char *p = line;
  while (n < maxFields) {
    const char *sep = memchr(p, '|', (size_t)(lineEnd - p));
    if (!sep) {
      starts[n] = p;
      lens[n] = (size_t)(lineEnd - p);
      n++;
      break;
    }
    starts[n] = p;
    lens[n] = (size_t)(sep - p);
    n++;
    p = sep + 1;
  }
  return n;
}

static int clampInt(int v, int lo, int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

static void applyGridPos(DomTile *t, const char **fs, const size_t *fl, int idx, int nf,
                         int cols, int *autoCol, int *autoRow, int *hasInfoSection, int isInfo) {
  if (nf >= idx + 4) {
    char b[16];
    trimCopy(b, sizeof b, fs[idx],     fl[idx]);     t->col = atoi(b);
    trimCopy(b, sizeof b, fs[idx + 1], fl[idx + 1]); t->row = atoi(b);
    trimCopy(b, sizeof b, fs[idx + 2], fl[idx + 2]); t->colSpan = clampInt(atoi(b), 1, cols);
    trimCopy(b, sizeof b, fs[idx + 3], fl[idx + 3]); t->rowSpan = clampInt(atoi(b), 1, 2);
    if (t->col + t->colSpan > cols) t->col = clampInt(cols - t->colSpan, 0, cols - 1);
    if (t->row < 0) t->row = 0;
  } else {
    if (!isInfo && *hasInfoSection && *autoCol > 0) { (*autoRow)++; *autoCol = 0; *hasInfoSection = 0; }
    if (*autoCol >= cols) { *autoCol = 0; (*autoRow)++; }
    t->col = (*autoCol)++;
    t->row = *autoRow;
    t->colSpan = 1;
    t->rowSpan = 1;
    if (isInfo) *hasInfoSection = 1;
  }
}

static int parseBody(const char *body, size_t len,
                     int *outCols, DomTile *tiles, int *nTiles) {
  int nt = 0;
  int cols = DOM_COLS_DEF;
  int autoCol = 0, autoRow = 0;
  int hasInfoSection = 0;
  const char *p = body, *end = body + len;

  while (p < end) {
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    const char *lineEnd = nl ? nl : end;
    if (lineEnd > p) {
      const char *fs[12];
      size_t fl[12];
      int nf = splitFields(p, lineEnd, fs, fl, 12);
      if (nf >= 2 && fl[0] == 4 && memcmp(fs[0], "GRID", 4) == 0) {
        char buf[16];
        trimCopy(buf, sizeof buf, fs[1], fl[1]);
        cols = clampInt(atoi(buf), DOM_COLS_MIN, DOM_COLS_MAX);
      } else if (nf >= 3 && fl[0] == 4 && memcmp(fs[0], "INFO", 4) == 0 && nt < DOM_TILE_MAX) {
        DomTile *t = &tiles[nt];
        memset(t, 0, sizeof *t);
        t->kind = DOM_KIND_INFO;
        t->btnId = -1;
        trimCopy(t->label, sizeof t->label, fs[1], fl[1]);
        trimCopy(t->value, sizeof t->value, fs[2], fl[2]);
        if (nf >= 4) trimCopy(t->icon, sizeof t->icon, fs[3], fl[3]);
        else snprintf(t->icon, sizeof t->icon, "house");
        if (nf >= 5) {
          char abuf[8];
          trimCopy(abuf, sizeof abuf, fs[4], fl[4]);
          t->active = atoi(abuf) != 0;
        } else {
          t->active = 1;
        }
        applyGridPos(t, fs, fl, 5, nf, cols, &autoCol, &autoRow, &hasInfoSection, 1);
        if (nf >= 10) trimCopy(t->iconColor, sizeof t->iconColor, fs[9], fl[9]);
        if (t->label[0] || t->value[0]) nt++;
      } else if (nf >= 4 && fl[0] == 3 && memcmp(fs[0], "BTN", 3) == 0 && nt < DOM_TILE_MAX) {
        DomTile *t = &tiles[nt];
        char idBuf[24];
        memset(t, 0, sizeof *t);
        t->kind = DOM_KIND_BTN;
        trimCopy(idBuf, sizeof idBuf, fs[1], fl[1]);
        t->btnId = atoi(idBuf);
        trimCopy(t->label, sizeof t->label, fs[2], fl[2]);
        trimCopy(t->value, sizeof t->value, fs[3], fl[3]);
        if (nf >= 5) trimCopy(t->icon, sizeof t->icon, fs[4], fl[4]);
        else snprintf(t->icon, sizeof t->icon, "power");
        if (nf >= 6) {
          char abuf[8];
          trimCopy(abuf, sizeof abuf, fs[5], fl[5]);
          t->active = atoi(abuf) != 0;
        } else {
          t->active = eqNoCase(t->value, "ON") || eqNoCase(t->value, "ATTIVA") || eqNoCase(t->value, "ACTIVE");
        }
        applyGridPos(t, fs, fl, 6, nf, cols, &autoCol, &autoRow, &hasInfoSection, 0);
        if (nf >= 11) trimCopy(t->iconColor, sizeof t->iconColor, fs[10], fl[10]);
        if (t->label[0]) nt++;
      } else if (nf >= 2 && fl[0] == 4 && memcmp(fs[0], "TEXT", 4) == 0 && nt < DOM_TILE_MAX) {
        DomTile *t = &tiles[nt];
        memset(t, 0, sizeof *t);
        t->kind = DOM_KIND_TEXT;
        t->btnId = -1;
        trimCopy(t->label, sizeof t->label, fs[1], fl[1]);
        applyGridPos(t, fs, fl, 2, nf, cols, &autoCol, &autoRow, &hasInfoSection, 0);
        if (t->label[0]) nt++;
      } else if (nf >= 1 && ((fl[0] == 5 && memcmp(fs[0], "HLINE", 5) == 0) ||
                             (fl[0] == 5 && memcmp(fs[0], "VLINE", 5) == 0)) && nt < DOM_TILE_MAX) {
        DomTile *t = &tiles[nt];
        memset(t, 0, sizeof *t);
        t->kind = memcmp(fs[0], "HLINE", 5) == 0 ? DOM_KIND_HLINE : DOM_KIND_VLINE;
        t->btnId = -1;
        applyGridPos(t, fs, fl, 1, nf, cols, &autoCol, &autoRow, &hasInfoSection, 0);
        nt++;
      }
    }
    p = nl ? nl + 1 : end;
  }
  *outCols = cols;
  *nTiles = nt;
  return nt > 0;
}

static int firstBtnIndex(const DomTile *tiles, int n) {
  int i;
  for (i = 0; i < n; i++) if (tiles[i].kind == DOM_KIND_BTN) return i;
  return -1;
}

static void sanitizeIconSlug(const char *src, char *dst, size_t cap) {
  size_t i = 0;
  if (!dst || !cap) return;
  if (src) {
    while (*src && i + 1 < cap) {
      char ch = *src++;
      if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
      if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
        dst[i++] = ch;
      }
    }
  }
  dst[i] = 0;
}

static const char *resolveIconAssetAlias(const char *name) {
  if (!name || !name[0]) return "aj_house";
  if (!strcmp(name, "cinema")) return "aj_clapperboard";
  if (!strcmp(name, "sun")) return "aj_sun-dim";
  return NULL;
}

static void resolveTileIcons(DomTile *tiles, int nt, const char *baseUrl) {
  char cleanBase[256] = "";
  size_t blen;
  int i;

  if (baseUrl && baseUrl[0]) {
    snprintf(cleanBase, sizeof cleanBase, "%s", baseUrl);
    blen = strlen(cleanBase);
    while (blen > 0 && cleanBase[blen - 1] == '/') cleanBase[--blen] = 0;
  }

  for (i = 0; i < nt; i++) {
    DomTile *t = &tiles[i];
    char slug[48], cand[64];
    const char *alias;
    t->localAsset[0] = 0;
    t->iconUrl[0] = 0;
    if (t->kind != DOM_KIND_INFO && t->kind != DOM_KIND_BTN) continue;

    sanitizeIconSlug(t->icon, slug, sizeof slug);
    if (!slug[0]) {
      snprintf(t->localAsset, sizeof t->localAsset, "aj_house");
      continue;
    }
    alias = resolveIconAssetAlias(slug);
    if (alias && gfx_icone_existe(alias)) {
      snprintf(t->localAsset, sizeof t->localAsset, "%s", alias);
      continue;
    }
    snprintf(cand, sizeof cand, "aj_%s", slug);
    if (gfx_icone_existe(cand)) {
      snprintf(t->localAsset, sizeof t->localAsset, "%s", cand);
      continue;
    }
    if (cleanBase[0]) {
      snprintf(t->iconUrl, sizeof t->iconUrl, "%s/icon/%s.png", cleanBase, slug);
    }
    snprintf(t->localAsset, sizeof t->localAsset, "aj_house");
  }
}

static void *workerThread(void *arg) {
  static const char *const HDRS[] = { "Cache-Control: no-store", NULL };
  DomReq *req = (DomReq *)arg;
  RedePedido p;
  RedeResposta r;
  DomTile tiles[DOM_TILE_MAX];
  int nt = 0, cols = DOM_COLS_DEF, ok = 0;
  char err[160] = "";

  memset(&p, 0, sizeof p);
  memset(&r, 0, sizeof r);
  p.metodo = "GET";
  p.url = req->url;
  p.cabecalhos = HDRS;
  p.prazo_ms = DOM_TIMEOUT_MS;
  p.max_bytes = 65536u;
  p.max_cabecalhos = 8192u;
  p.seguir = 1;

  rede_pedir(&p, &r);
  if (r.erro == REDE_OK && r.status >= 200 && r.status < 300 && r.corpo && r.n_corpo > 0) {
    parseBody(r.corpo, r.n_corpo, &cols, tiles, &nt);
    resolveTileIcons(tiles, nt, req->baseUrl);
    ok = 1;
  } else if (r.erro == REDE_PRAZO) {
    snprintf(err, sizeof err, "%s", i18n("Tempo esgotado ao conectar à Domótica."));
  } else if (r.status > 0) {
    snprintf(err, sizeof err, "HTTP %d", r.status);
  } else {
    snprintf(err, sizeof err, "%s", i18n("Erro ao conectar à Domótica."));
  }
  rede_resposta_limpar(&r);

  SDL_LockMutex(mtx());
  if (req->gen == gGen) {
    int hadErr = gErrMsg[0] != 0;
    gInFlight = 0;
    gPressedId = -1;
    gLastDoneMs = SDL_GetTicks();
    if (ok) {
      int prevBtnId = (gFoco >= 0 && gFoco < gNTiles && gTiles[gFoco].kind == DOM_KIND_BTN)
                        ? gTiles[gFoco].btnId : -1;
      gGridCols = cols;
      if (nt > 0) memcpy(gTiles, tiles, (size_t)nt * sizeof *tiles);
      gNTiles = nt;
      gHasData = 1;
      gErrMsg[0] = 0;
      gFoco = -1;
      if (prevBtnId >= 0) {
        int i;
        for (i = 0; i < gNTiles; i++) {
          if (gTiles[i].kind == DOM_KIND_BTN && gTiles[i].btnId == prevBtnId) {
            gFoco = i;
            break;
          }
        }
      }
      if (gFoco < 0) gFoco = firstBtnIndex(gTiles, gNTiles);
    } else {
      snprintf(gErrMsg, sizeof gErrMsg, "%s", err);
      if (req->isPress || !hadErr) gPendingErrToast = 1;
    }
  }
  SDL_UnlockMutex(mtx());

  free(req);
  return NULL;
}

static void dispatchRequest(int isPress, int btnId) {
  const char *base = ajustes_domotica_url();
  DomReq *req;
  pthread_t th;

  if (!base || !base[0]) {
    SDL_LockMutex(mtx());
    gInFlight = 0;
    gPressedId = -1;
    gHasData = 0;
    gNTiles = 0;
    gFoco = -1;
    snprintf(gErrMsg, sizeof gErrMsg, "%s", i18n("Não configurado"));
    SDL_UnlockMutex(mtx());
    return;
  }

  req = (DomReq *)calloc(1, sizeof *req);
  if (!req) return;
  snprintf(req->baseUrl, sizeof req->baseUrl, "%s", base);
  if (isPress) snprintf(req->url, sizeof req->url, "%s/premi/%d", base, btnId);
  else snprintf(req->url, sizeof req->url, "%s/stato", base);
  req->isPress = isPress;
  req->btnId = btnId;

  SDL_LockMutex(mtx());
  if (isPress) gGen++;
  req->gen = gGen;
  gInFlight = isPress ? 2 : 1;
  gPressedId = isPress ? btnId : -1;
  gNeedInitial = 0;
  SDL_UnlockMutex(mtx());

  if (pthread_create(&th, NULL, workerThread, req) == 0) {
    pthread_detach(th);
  } else {
    uint64_t reqGen = req->gen;
    free(req);
    SDL_LockMutex(mtx());
    if (reqGen == gGen) {
      gInFlight = 0;
      gPressedId = -1;
    }
    SDL_UnlockMutex(mtx());
  }
}

void domotica_iniciar(void) {
  int i;
  SDL_LockMutex(mtx());
  gGen++;
  gInFlight = 0;
  gPressedId = -1;
  gHasData = 0;
  gNTiles = 0;
  gGridCols = DOM_COLS_DEF;
  gErrMsg[0] = 0;
  gPendingErrToast = 0;
  gLastDoneMs = 0;
  gNeedInitial = 1;
  gFoco = -1;
  SDL_UnlockMutex(mtx());

  gSair = 0;
  gPediuRelogio = 0;
  gScrollY = 0.0f;
  for (i = 0; i < DOM_TILE_MAX; i++) gAnimFoco[i] = 0.0f;
  dispatchRequest(0, -1);
}

void domotica_encerrar(void) {
  SDL_LockMutex(mtx());
  gGen++;
  gInFlight = 0;
  gPressedId = -1;
  gNeedInitial = 0;
  SDL_UnlockMutex(mtx());
}

static void tileCenter(const DomTile *t, float *cx, float *cy) {
  *cx = (float)t->col + (float)t->colSpan * 0.5f;
  *cy = (float)t->row + (float)t->rowSpan * 0.5f;
}

// Geometric D-pad step among BTN tiles only; returns 1 if focus moved, 0 if edge reached.
static int moveGridFocus(const DomTile *tiles, int n, int dx, int dy) {
  int cur = gFoco;
  int i, best = -1;
  float bestScore = 1e9f;
  float cx0, cy0;

  if (cur < 0 || cur >= n || tiles[cur].kind != DOM_KIND_BTN) {
    int first = firstBtnIndex(tiles, n);
    if (first >= 0) { gFoco = first; return 1; }
    return 0;
  }

  tileCenter(&tiles[cur], &cx0, &cy0);
  for (i = 0; i < n; i++) {
    float cx, cy, primary, cross, score;
    if (i == cur || tiles[i].kind != DOM_KIND_BTN) continue;
    tileCenter(&tiles[i], &cx, &cy);
    if (dx < 0) {
      if (cx >= cx0 - 0.05f) continue;
      primary = cx0 - cx;
      cross = fabsf(cy - cy0);
    } else if (dx > 0) {
      if (cx <= cx0 + 0.05f) continue;
      primary = cx - cx0;
      cross = fabsf(cy - cy0);
    } else if (dy < 0) {
      if (cy >= cy0 - 0.05f) continue;
      primary = cy0 - cy;
      cross = fabsf(cx - cx0);
    } else {
      if (cy <= cy0 + 0.05f) continue;
      primary = cy - cy0;
      cross = fabsf(cx - cx0);
    }
    score = primary + cross * 2.8f;
    if (score < bestScore) {
      bestScore = score;
      best = i;
    }
  }
  if (best >= 0) {
    gFoco = best;
    return 1;
  }
  return 0;
}

void domotica_evento(const SDL_Event *e) {
  DomTile tiles[DOM_TILE_MAX];
  int nTiles = 0, pressId = -1;
  SDL_Keycode k;
  int sc;

  gPediuRelogio = 0;
  if (!e || e->type != SDL_KEYDOWN) return;
  k = e->key.keysym.sym;
  sc = e->key.keysym.scancode;

  if (sc == NV_SCANCODE_BACK || k == SDLK_AC_BACK || k == SDLK_ESCAPE ||
      k == SDLK_BACKSPACE || k == SDLK_DELETE) {
    gSair = 1;
    return;
  }

  SDL_LockMutex(mtx());
  nTiles = gNTiles;
  if (nTiles > 0) memcpy(tiles, gTiles, (size_t)nTiles * sizeof *tiles);
  if (gFoco < 0 || gFoco >= nTiles || tiles[gFoco].kind != DOM_KIND_BTN) {
    gFoco = firstBtnIndex(tiles, nTiles);
  }
  if (gFoco >= 0 && gFoco < nTiles && tiles[gFoco].kind == DOM_KIND_BTN) {
    pressId = tiles[gFoco].btnId;
  }
  SDL_UnlockMutex(mtx());

  switch (k) {
    case SDLK_LEFT:
      if (!moveGridFocus(tiles, nTiles, -1, 0)) gSair = 1;
      break;
    case SDLK_RIGHT:
      moveGridFocus(tiles, nTiles, 1, 0);
      break;
    case SDLK_UP:
      if (!moveGridFocus(tiles, nTiles, 0, -1)) gPediuRelogio = 1;
      break;
    case SDLK_DOWN:
      moveGridFocus(tiles, nTiles, 0, 1);
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
      if (pressId >= 0) dispatchRequest(1, pressId);
      break;
    default:
      break;
  }
}

// Refresh every DOM_REFRESH_MS while the screen or the player panel is up.
static void pollStep(Uint32 agora) {
  int due;
  SDL_LockMutex(mtx());
  due = !gInFlight && (gNeedInitial ||
        (gLastDoneMs != 0 && (Uint32)(agora - gLastDoneMs) >= DOM_REFRESH_MS));
  SDL_UnlockMutex(mtx());
  if (due) dispatchRequest(0, -1);
}

void domotica_atualizar(float dt, Uint32 agora) {
  int nTiles = 0, errToast = 0;
  char errCopy[160] = "";
  DomTile focoTile;
  int hasFoco = 0;
  int i;
  float passo = DOM_TILE_H + DOM_GAP;
  float maxRowEnd = 0.0f;
  float visH, maxScroll;

  SDL_LockMutex(mtx());
  nTiles = gNTiles;
  if (gPendingErrToast) {
    errToast = 1;
    gPendingErrToast = 0;
    snprintf(errCopy, sizeof errCopy, "%s", gErrMsg);
  }
  if (gFoco >= 0 && gFoco < nTiles && gTiles[gFoco].kind == DOM_KIND_BTN) {
    focoTile = gTiles[gFoco];
    hasFoco = 1;
  }
  for (i = 0; i < nTiles; i++) {
    float endY = (float)(gTiles[i].row + gTiles[i].rowSpan) * passo - DOM_GAP;
    if (endY > maxRowEnd) maxRowEnd = endY;
  }
  SDL_UnlockMutex(mtx());

  if (errToast && errCopy[0]) {
    ilha_avisar("domotica", ILHA_ERRO, "aj_house", errCopy, 4000u, 0);
  }

  pollStep(agora);

  for (i = 0; i < nTiles && i < DOM_TILE_MAX; i++) {
    gAnimFoco[i] = anim_mola(gAnimFoco[i], i == gFoco ? 1.0f : 0.0f, dt, NV_MOLA_FOCO);
  }

  visH = gGridVisH > DOM_TILE_H ? gGridVisH : DOM_TILE_H;
  if (hasFoco) {
    float fy = (float)focoTile.row * passo;
    float fh = (float)focoTile.rowSpan * DOM_TILE_H + (float)(focoTile.rowSpan - 1) * DOM_GAP;
    if (fy + fh - gScrollY > visH) gScrollY = fy + fh - visH;
    if (fy - gScrollY < 0.0f) gScrollY = fy;
  }
  maxScroll = maxRowEnd - visH;
  if (maxScroll < 0.0f) maxScroll = 0.0f;
  if (gScrollY > maxScroll) gScrollY = maxScroll;
  if (gScrollY < 0.0f) gScrollY = 0.0f;
}

int domotica_quer_sair(void) {
  int s = gSair;
  gSair = 0;
  return s;
}

int domotica_pediu_relogio(void) {
  int v = gPediuRelogio;
  gPediuRelogio = 0;
  return v;
}

static void ponteiroTile(int i, int b) {
  (void)b;
  if (i >= 0 && i < gNTiles && gTiles[i].kind == DOM_KIND_BTN) gFoco = i;
}

static int hexNib(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

static int parseHexColor(const char *s, float *r, float *g, float *b) {
  int d[6], i;
  if (!s || s[0] != '#' || strlen(s) != 7) return 0;
  for (i = 0; i < 6; i++) {
    d[i] = hexNib(s[i + 1]);
    if (d[i] < 0) return 0;
  }
  *r = (float)((d[0] << 4) | d[1]) / 255.0f;
  *g = (float)((d[2] << 4) | d[3]) / 255.0f;
  *b = (float)((d[4] << 4) | d[5]) / 255.0f;
  return 1;
}

static void resolveIconColor(const char *name, const char *hexOverride, int active,
                             float *r, float *g, float *b) {
  if (!active) {
    *r = 0.50f; *g = 0.53f; *b = 0.58f;
    return;
  }
  if (parseHexColor(hexOverride, r, g, b)) return;
  if (!strcmp(name, "flame")) { *r = 1.00f; *g = 0.42f; *b = 0.17f; return; }
  if (!strcmp(name, "lightbulb")) { *r = 0.98f; *g = 0.78f; *b = 0.22f; return; }
  if (!strcmp(name, "cinema")) { *r = 0.75f; *g = 0.52f; *b = 0.99f; return; }
  if (!strcmp(name, "sun")) { *r = 0.98f; *g = 0.82f; *b = 0.24f; return; }
  if (!strcmp(name, "cloud-sun")) { *r = 0.98f; *g = 0.86f; *b = 0.36f; return; }
  if (!strcmp(name, "cloud-rain")) { *r = 0.38f; *g = 0.68f; *b = 0.98f; return; }
  if (!strcmp(name, "cloud-lightning")) { *r = 0.68f; *g = 0.56f; *b = 0.98f; return; }
  if (!strcmp(name, "snowflake")) { *r = 0.72f; *g = 0.92f; *b = 1.00f; return; }
  if (!strcmp(name, "cloud")) { *r = 0.82f; *g = 0.86f; *b = 0.92f; return; }
  if (!strcmp(name, "moon")) { *r = 0.78f; *g = 0.72f; *b = 0.98f; return; }
  if (!strcmp(name, "thermometer")) { *r = 0.98f; *g = 0.58f; *b = 0.28f; return; }
  if (!strcmp(name, "droplet")) { *r = 0.28f; *g = 0.76f; *b = 0.98f; return; }
  if (!strcmp(name, "fan")) { *r = 0.34f; *g = 0.85f; *b = 0.78f; return; }
  if (!strcmp(name, "sparkles")) { *r = 0.38f; *g = 0.68f; *b = 0.98f; return; }
  if (!strcmp(name, "plug") || !strcmp(name, "power")) { *r = 0.26f; *g = 0.82f; *b = 0.48f; return; }
  *r = 0.86f; *g = 0.90f; *b = 0.96f;
}

/* ---------------- Overlay notifications (info / warning / question / critical) ---------------- */
#define DOM_NOTIFY_Q_MAX    16
#define DOM_NOTIFY_POLL_MS  2000u

enum {
  DOM_CAT_INFO = 0,
  DOM_CAT_WARNING = 1,
  DOM_CAT_QUESTION = 2,
  DOM_CAT_CRITICAL = 3
};

typedef struct {
  unsigned long id;
  int           cat;
  uint64_t      seq;
  char          tag[64];
  char          msg[240];
} DomNotifyItem;

typedef struct {
  char          url[320];
  unsigned long id;
  char          tag[64];
  int           yes;
} DomNotifyReplyReq;

static pthread_once_t gNotifyOnce = PTHREAD_ONCE_INIT;
static SDL_mutex     *gNotifyMtx = NULL;
static int            gNotifyInFlight = 0;
static Uint32         gNotifyLastPollMs = 0;
static uint64_t       gNotifySeq = 0;
static DomNotifyItem  gNotifyQ[DOM_NOTIFY_Q_MAX];
static int            gNotifyQCount = 0;
static int            gNotifyActive = 0;
static DomNotifyItem  gNotifyCurr;
static Uint32         gNotifyShownAt = 0;
static int            gNotifyQuestSel = 0; /* 0 = No (default), 1 = Si */

static void notifyInitMtx(void) { gNotifyMtx = SDL_CreateMutex(); }
static void notifyEnsureMtx(void) { pthread_once(&gNotifyOnce, notifyInitMtx); }

static int parseNotifyCategory(const char *s) {
  if (!s) return DOM_CAT_INFO;
  if (eqNoCase(s, "critical")) return DOM_CAT_CRITICAL;
  if (eqNoCase(s, "question")) return DOM_CAT_QUESTION;
  if (eqNoCase(s, "warning"))  return DOM_CAT_WARNING;
  return DOM_CAT_INFO;
}

static void notifyEnqueueLocked(unsigned long id, int cat, const char *tag, const char *msg) {
  int i, insertAt;
  DomNotifyItem item;
  if (!msg || !msg[0]) return;
  if (cat == DOM_CAT_INFO && ajustes_domotica_info_s() <= 0) return;
  if (cat == DOM_CAT_WARNING && ajustes_domotica_warn_s() <= 0) return;
  for (i = 0; i < gNotifyQCount; i++) {
    if (gNotifyQ[i].id == id) return;
  }
  if (gNotifyActive && gNotifyCurr.id == id) return;

  memset(&item, 0, sizeof item);
  item.id = id;
  item.cat = cat;
  item.seq = ++gNotifySeq;
  if (tag && tag[0]) snprintf(item.tag, sizeof item.tag, "%s", tag);
  snprintf(item.msg, sizeof item.msg, "%s", msg);

  if (gNotifyQCount >= DOM_NOTIFY_Q_MAX) {
    gNotifyQCount = DOM_NOTIFY_Q_MAX - 1;
  }
  /* Keep queue sorted: highest category first, then oldest seq first */
  insertAt = gNotifyQCount;
  for (i = 0; i < gNotifyQCount; i++) {
    if (item.cat > gNotifyQ[i].cat ||
        (item.cat == gNotifyQ[i].cat && item.seq < gNotifyQ[i].seq)) {
      insertAt = i;
      break;
    }
  }
  for (i = gNotifyQCount; i > insertAt; i--) {
    gNotifyQ[i] = gNotifyQ[i - 1];
  }
  gNotifyQ[insertAt] = item;
  gNotifyQCount++;
}

static void *notifyReplyThread(void *arg) {
  DomNotifyReplyReq *req = (DomNotifyReplyReq *)arg;
  static const char *const hdrs[] = { "Content-Type: application/json", NULL };
  char safeTag[128];
  char body[384];
  int status = 0;
  size_t i, j = 0;
  char *resp;

  for (i = 0; req->tag[i] && j + 2 < sizeof safeTag; i++) {
    char c = req->tag[i];
    if (c == '"' || c == '\\') safeTag[j++] = '\\';
    if ((unsigned char)c >= 0x20) safeTag[j++] = c;
  }
  safeTag[j] = '\0';

  snprintf(body, sizeof body, "{\"id\":%lu,\"answer\":\"%s\",\"tag\":\"%s\"}",
           req->id, req->yes ? "yes" : "no", safeTag);
  resp = rede_postar_st(req->url, 4, hdrs, body, &status);
  free(resp);
  free(req);
  return NULL;
}

static void notifySendReply(unsigned long id, const char *tag, int yes) {
  const char *base = ajustes_domotica_url();
  DomNotifyReplyReq *req;
  pthread_t th;
  if (!base || !base[0] || id == 0) return;
  req = (DomNotifyReplyReq *)calloc(1, sizeof *req);
  if (!req) return;
  snprintf(req->url, sizeof req->url, "%s/nuvio/notify/reply", base);
  req->id = id;
  if (tag && tag[0]) snprintf(req->tag, sizeof req->tag, "%s", tag);
  req->yes = yes ? 1 : 0;
  if (pthread_create(&th, NULL, notifyReplyThread, req) == 0) {
    pthread_detach(th);
  } else {
    free(req);
  }
}

static void *notifyPollThread(void *arg) {
  char *url = (char *)arg;
  char *body = rede_baixar(url, 3);
  free(url);
  if (body) {
    char *line = body;
    while (*line) {
      char *nl = strpbrk(line, "\r\n");
      char *f1, *f2, *f3;
      if (nl) *nl = '\0';
      f1 = strchr(line, '\t');
      if (f1) {
        *f1 = '\0';
        f2 = strchr(f1 + 1, '\t');
        if (f2) {
          const char *tag = "";
          const char *msg = f2 + 1;
          unsigned long id;
          int cat;
          *f2 = '\0';
          f3 = strchr(f2 + 1, '\t');
          if (f3) {
            *f3 = '\0';
            tag = f2 + 1;
            msg = f3 + 1;
          }
          id = strtoul(line, NULL, 10);
          cat = parseNotifyCategory(f1 + 1);
          notifyEnsureMtx();
          SDL_LockMutex(gNotifyMtx);
          notifyEnqueueLocked(id, cat, tag, msg);
          SDL_UnlockMutex(gNotifyMtx);
        }
      }
      if (!nl) break;
      line = nl + 1;
      while (*line == '\r' || *line == '\n') line++;
    }
    free(body);
  }
  notifyEnsureMtx();
  SDL_LockMutex(gNotifyMtx);
  gNotifyInFlight = 0;
  SDL_UnlockMutex(gNotifyMtx);
  return NULL;
}

void domotica_notify_atualizar(Uint32 agora) {
  const char *base = ajustes_domotica_url();
  unsigned long timeoutReplyId = 0;
  char timeoutReplyTag[64];
  if (!base || !base[0]) return;

  timeoutReplyTag[0] = '\0';
  notifyEnsureMtx();
  SDL_LockMutex(gNotifyMtx);

  if (gNotifyActive) {
    if (gNotifyCurr.cat < DOM_CAT_QUESTION) {
      int durS = (gNotifyCurr.cat == DOM_CAT_WARNING)
                     ? ajustes_domotica_warn_s()
                     : ajustes_domotica_info_s();
      if (durS <= 0 || (agora - gNotifyShownAt) >= (Uint32)durS * 1000u) {
        gNotifyActive = 0;
      } else if (gNotifyQCount > 0 && gNotifyQ[0].cat >= DOM_CAT_QUESTION) {
        /* Question/Critical preempts non-interactive notices immediately */
        gNotifyActive = 0;
      }
    } else if (gNotifyCurr.cat == DOM_CAT_QUESTION) {
      int durS = ajustes_domotica_quest_s();
      if (durS > 0 && (agora - gNotifyShownAt) >= (Uint32)durS * 1000u) {
        timeoutReplyId = gNotifyCurr.id;
        snprintf(timeoutReplyTag, sizeof timeoutReplyTag, "%s", gNotifyCurr.tag);
        gNotifyActive = 0;
      }
    }
  }

  if (!gNotifyActive && gNotifyQCount > 0) {
    int i;
    gNotifyCurr = gNotifyQ[0];
    for (i = 1; i < gNotifyQCount; i++) gNotifyQ[i - 1] = gNotifyQ[i];
    gNotifyQCount--;
    gNotifyActive = 1;
    gNotifyShownAt = agora;
    gNotifyQuestSel = 0; /* Default to No for safety */
  }

  if (!gNotifyInFlight && (agora - gNotifyLastPollMs) >= DOM_NOTIFY_POLL_MS) {
    char *url = (char *)malloc(320);
    if (url) {
      pthread_t th;
      snprintf(url, 320, "%s/nuvio/notify?v=2", base);
      gNotifyInFlight = 1;
      gNotifyLastPollMs = agora;
      if (pthread_create(&th, NULL, notifyPollThread, url) == 0) {
        pthread_detach(th);
      } else {
        gNotifyInFlight = 0;
        free(url);
      }
    }
  }

  SDL_UnlockMutex(gNotifyMtx);
  if (timeoutReplyId > 0) {
    notifySendReply(timeoutReplyId, timeoutReplyTag, 0);
  }
}

int domotica_notify_evento(const SDL_Event *e) {
  int handled = 0;
  unsigned long replyId = 0;
  char replyTag[64];
  int replyYes = 0;

  if (!e || e->type != SDL_KEYDOWN) return 0;
  replyTag[0] = '\0';

  notifyEnsureMtx();
  SDL_LockMutex(gNotifyMtx);
  if (gNotifyActive) {
    SDL_Keycode k = e->key.keysym.sym;
    int sc = e->key.keysym.scancode;
    int isOk = (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SELECT || k == SDLK_SPACE);
    int isBack = (sc == NV_SCANCODE_BACK || k == SDLK_ESCAPE ||
                  k == SDLK_AC_BACK || k == SDLK_BACKSPACE);

    if (gNotifyCurr.cat == DOM_CAT_CRITICAL) {
      if (isOk || isBack) {
        gNotifyActive = 0;
        handled = 1;
      }
    } else if (gNotifyCurr.cat == DOM_CAT_QUESTION) {
      if (k == SDLK_LEFT) {
        gNotifyQuestSel = 1; /* Sì */
        handled = 1;
      } else if (k == SDLK_RIGHT) {
        gNotifyQuestSel = 0; /* No */
        handled = 1;
      } else if (isOk) {
        replyId = gNotifyCurr.id;
        snprintf(replyTag, sizeof replyTag, "%s", gNotifyCurr.tag);
        replyYes = gNotifyQuestSel;
        gNotifyActive = 0;
        handled = 1;
      } else if (isBack) {
        replyId = gNotifyCurr.id;
        snprintf(replyTag, sizeof replyTag, "%s", gNotifyCurr.tag);
        replyYes = 0;
        gNotifyActive = 0;
        handled = 1;
      }
    }
  }
  SDL_UnlockMutex(gNotifyMtx);

  if (replyId > 0) {
    notifySendReply(replyId, replyTag, replyYes);
  }
  return handled;
}

void domotica_notify_desenhar(Uint32 agora) {
  DomNotifyItem item;
  int active = 0, questSel = 0;
  float bgR, bgG, bgB, bdR, bdG, bdB;
  const char *iconName;
  // Own text size (Ajustes > Domotica), independent from the interface and text
  // scales: this overlay is drawn on the real 1920x1080 layout. The whole banner
  // grows with it (k = 1 keeps the original 33 px look).
  static const TxtEstilo MSG[4]  = { TXT_G26B, TXT_AJ_INSP, TXT_V2_INSP, TXT_G52B };
  static const TxtEstilo CHIP[4] = { TXT_AJ_CHIP, TXT_AJ_CHIP, TXT_ILHA_NOME, TXT_G30B };
  static const float CORPO[4] = { 26.0f, 33.0f, 42.0f, 52.0f };
  int tam = ajustes_domotica_texto();
  float k = CORPO[tam] / 33.0f;
  float h1 = 68.0f * k, h = h1, padX = 24.0f * k, iconSz = 30.0f * k, sepX = 16.0f * k;
  float pillH = 38.0f * k, leading = CORPO[tam] * 1.24f;
  float maxW = 1120.0f * k, minW = 360.0f * k;
  float actionsW = 0.0f, chrome, availMsg;
  int msgW, pos, duas;
  float w, x, y;
  GfxRect box;
  TxtLinha lMsg;

  (void)agora;
  notifyEnsureMtx();
  SDL_LockMutex(gNotifyMtx);
  if (gNotifyActive) {
    active = 1;
    item = gNotifyCurr;
    questSel = gNotifyQuestSel;
  }
  SDL_UnlockMutex(gNotifyMtx);
  if (!active) return;

  if (item.cat == DOM_CAT_CRITICAL) {
    bgR = 0.36f; bgG = 0.06f; bgB = 0.08f;
    bdR = 0.96f; bdG = 0.24f; bdB = 0.24f;
    iconName = "aj_triangle-alert";
    actionsW = 74.0f * k;
  } else if (item.cat == DOM_CAT_QUESTION) {
    bgR = 0.07f; bgG = 0.14f; bgB = 0.22f;
    bdR = 0.24f; bdG = 0.78f; bdB = 0.92f;
    iconName = "aj_info";
    actionsW = 152.0f * k;
  } else if (item.cat == DOM_CAT_WARNING) {
    bgR = 0.28f; bgG = 0.19f; bgB = 0.05f;
    bdR = 0.96f; bdG = 0.72f; bdB = 0.18f;
    iconName = "aj_triangle-alert";
  } else {
    bgR = 0.08f; bgG = 0.13f; bgB = 0.22f;
    bdR = 0.30f; bdG = 0.62f; bdB = 0.96f;
    iconName = "aj_info";
  }

  if (maxW > NV_TELA_W - 96.0f) maxW = NV_TELA_W - 96.0f;
  msgW = txt_largura(MSG[tam], item.msg);
  chrome = padX * 2.0f + iconSz + sepX + (actionsW > 0.0f ? actionsW + 18.0f * k : 0.0f);
  w = chrome + (float)msgW + 2.0f;
  duas = w > maxW;          /* long message: wraps to two lines instead of being cut */
  if (duas) h += leading;
  if (w < minW) w = minW;
  if (w > maxW) w = maxW;
  availMsg = w - chrome;

  pos = ajustes_domotica_pos();
  if (pos == 1) {          /* Alto direita */
    x = NV_TELA_W - 48.0f - w;
    y = 44.0f;
  } else if (pos == 2) {   /* Alto esquerda */
    x = 48.0f;
    y = 44.0f;
  } else if (pos == 3) {   /* Basso centro */
    x = (NV_TELA_W - w) * 0.5f;
    y = NV_TELA_H - 44.0f - h;
  } else {                 /* 0: Alto centro */
    x = (NV_TELA_W - w) * 0.5f;
    y = 44.0f;
  }

  box = (GfxRect){ x, y, w, h };
  gfx_cor(box, h1 * 0.5f / h, bgR, bgG, bgB, 0.94f);
  gfx_anel(box, h1 * 0.5f / h, 2.5f, bdR, bdG, bdB, 0.96f);
  gfx_icone((GfxRect){ x + padX, y + (h - iconSz) * 0.5f, iconSz, iconSz },
            iconName, bdR, bdG, bdB, 1.0f);

  if (duas) {
    float bh = txt_bloco_corta(MSG[tam], item.msg, 248, 249, 252, 0.0f, 0.0f, availMsg, leading, 0.0f, 2);
    txt_bloco_corta(MSG[tam], item.msg, 248, 249, 252, x + padX + iconSz + sepX,
                    y + (h - bh) * 0.5f, availMsg, leading, 1.0f, 2);
  } else {
    lMsg = txt_linha_corta(MSG[tam], item.msg, 248, 249, 252, 255, availMsg);
    txt_desenhar_alpha(lMsg, x + padX + iconSz + sepX, y + (h - (float)lMsg.h) * 0.5f, 1.0f);
  }

  if (item.cat == DOM_CAT_CRITICAL) {
    GfxRect okPill = { x + w - padX - actionsW, y + (h - pillH) * 0.5f, actionsW, pillH };
    TxtLinha lOk = txt_linha_corta(CHIP[tam], "OK", 255, 255, 255, 255, actionsW - 10.0f);
    gfx_cor(okPill, 0.5f, 0.92f, 0.22f, 0.22f, 0.96f);
    gfx_anel(okPill, 0.5f, 2.0f, 1.0f, 1.0f, 1.0f, 0.92f);
    txt_desenhar_alpha(lOk,
                       okPill.x + (okPill.w - (float)lOk.w) * 0.5f,
                       okPill.y + (okPill.h - (float)lOk.h) * 0.5f,
                       1.0f);
  } else if (item.cat == DOM_CAT_QUESTION) {
    float btnW = 70.0f * k, gap = 12.0f * k;
    float bx = x + w - padX - (btnW * 2.0f + gap);
    float by = y + (h - pillH) * 0.5f;
    GfxRect yesPill = { bx, by, btnW, pillH };
    GfxRect noPill  = { bx + btnW + gap, by, btnW, pillH };
    int yesSel = (questSel == 1);
    TxtLinha lYes = txt_linha_corta(CHIP[tam], "Sì",
                                    yesSel ? 255 : 195, yesSel ? 255 : 205, yesSel ? 255 : 218, 255, btnW - 10.0f);
    TxtLinha lNo  = txt_linha_corta(CHIP[tam], "No",
                                    !yesSel ? 255 : 195, !yesSel ? 255 : 205, !yesSel ? 255 : 218, 255, btnW - 10.0f);

    gfx_cor(yesPill, 0.5f, yesSel ? 0.16f : 0.14f, yesSel ? 0.66f : 0.22f, yesSel ? 0.42f : 0.30f, yesSel ? 0.98f : 0.72f);
    if (yesSel) gfx_anel(yesPill, 0.5f, 2.0f, 1.0f, 1.0f, 1.0f, 0.95f);
    txt_desenhar_alpha(lYes,
                       yesPill.x + (yesPill.w - (float)lYes.w) * 0.5f,
                       yesPill.y + (yesPill.h - (float)lYes.h) * 0.5f,
                       1.0f);

    gfx_cor(noPill, 0.5f, !yesSel ? 0.74f : 0.14f, !yesSel ? 0.24f : 0.22f, !yesSel ? 0.26f : 0.30f, !yesSel ? 0.98f : 0.72f);
    if (!yesSel) gfx_anel(noPill, 0.5f, 2.0f, 1.0f, 1.0f, 1.0f, 0.95f);
    txt_desenhar_alpha(lNo,
                       noPill.x + (noPill.w - (float)lNo.w) * 0.5f,
                       noPill.y + (noPill.h - (float)lNo.h) * 0.5f,
                       1.0f);
  }
}

// One INFO/BTN card, shared by the full screen and the player panel (`painel`).
static void drawCard(const DomTile *t, GfxRect card, int emFoco, float f,
                     int busyBtn, int painel, float a) {
  float raio = 20.0f / card.h;
  float ar, ag, ab, ir, ig, ib;
  int vidro = ajustes_vidro();
  GfxRect icoRect;
  ajustes_acento(&ar, &ag, &ab);

  if (painel) {
    // Island material behind: buttons are filled, read-only values only outlined.
    if (t->kind == DOM_KIND_BTN) gfx_cor(card, raio, 1.0f, 1.0f, 1.0f, (0.09f + 0.09f * f) * a);
  } else if (vidro) {
    gfx_vidro_chip(card, raio, emFoco ? 0.16f : 0.08f, 1.0f);
    if (f > 0.01f) gfx_cor(card, raio, 1.0f, 1.0f, 1.0f, 0.08f * f);
  } else {
    float bgR = emFoco ? 0.19f : 0.12f;
    float bgG = emFoco ? 0.21f : 0.13f;
    float bgB = emFoco ? 0.26f : 0.16f;
    gfx_cor(card, raio, bgR, bgG, bgB, 0.94f);
  }

  if ((painel || t->kind == DOM_KIND_BTN) && (emFoco || f > 0.05f)) {
    float al = (emFoco ? 1.0f : f) * a * (t->kind == DOM_KIND_BTN ? 1.0f : 0.55f);
    if (vidro && !ajustes_foco_acento()) {
      gfx_anel_fora(card, raio, 2.0f, 2.5f, 1.0f, 1.0f, 1.0f, 0.92f * al);
    } else {
      gfx_anel_fora(card, raio, 2.0f, 3.0f, ar, ag, ab, al);
    }
  } else {
    gfx_anel(card, raio, 1.0f, 1.0f, 1.0f, 1.0f, (painel && t->kind != DOM_KIND_BTN ? 0.16f : 0.07f) * a);
  }

  resolveIconColor(t->icon, t->iconColor, t->active, &ir, &ig, &ib);
  icoRect = (GfxRect){ card.x + 20.0f, card.y + 18.0f, 32.0f, 32.0f };
  if (!t->iconUrl[0] || !gfx_icone_url(icoRect, t->iconUrl, ir, ig, ib, a)) {
    gfx_icone(icoRect, t->localAsset[0] ? t->localAsset : "aj_house", ir, ig, ib, a);
  }

  {
    TxtLinha lbl = txt_linha_corta(TXT_ILHA_SUB, t->label, 188, 192, 204, 255, card.w - 78.0f);
    txt_desenhar_alpha(lbl, card.x + 62.0f, card.y + 22.0f, a);
  }

  if (t->kind == DOM_KIND_INFO) {
    TxtLinha val = txt_linha_corta(TXT_AJ_INSP, t->value, 246, 247, 250, 255, card.w - 40.0f);
    txt_desenhar_alpha(val, card.x + 20.0f, card.y + card.h - 54.0f, a);
  } else {
    int isOn = eqNoCase(t->value, "ON");
    int isAttiva = eqNoCase(t->value, "ATTIVA") || eqNoCase(t->value, "ACTIVE");
    const char *badgeTxt = busyBtn ? "..." : t->value;
    float pr, pg, pb, pa;
    float badgeW, badgeH = 38.0f;
    GfxRect pill;
    TxtLinha lBadge;

    if (isOn) { pr = 0.14f; pg = 0.72f; pb = 0.40f; pa = 0.95f; }
    else if (isAttiva) { pr = ar; pg = ag; pb = ab; pa = 0.92f; }
    else { pr = 1.0f; pg = 1.0f; pb = 1.0f; pa = 0.12f; }

    {
      int bw = txt_largura(TXT_AJ_CHIP, badgeTxt);
      badgeW = (float)bw + 30.0f;
      if (badgeW < 84.0f) badgeW = 84.0f;
      if (badgeW > card.w - 40.0f) badgeW = card.w - 40.0f;
    }
    pill = (GfxRect){
      card.x + card.w - 18.0f - badgeW,
      card.y + card.h - 18.0f - badgeH,
      badgeW,
      badgeH
    };
    gfx_cor(pill, 0.5f, pr, pg, pb, pa * a);
    lBadge = txt_linha_corta(TXT_AJ_CHIP, badgeTxt,
                             (isOn || isAttiva) ? 255 : 210,
                             (isOn || isAttiva) ? 255 : 213,
                             (isOn || isAttiva) ? 255 : 220,
                             255, pill.w - 14.0f);
    txt_desenhar_alpha(lBadge,
                       pill.x + (pill.w - (float)lBadge.w) * 0.5f,
                       pill.y + (pill.h - (float)lBadge.h) * 0.5f,
                       a);
  }
}

void domotica_desenhar(Uint32 agora) {
  DomTile tiles[DOM_TILE_MAX];
  int nTiles, cols, hasData, inFlight, pressedId;
  char errCopy[160];
  float x0 = ajustes_conteudo_x();
  float xDir = NV_TELA_W - NV_LEGACY_CONTENT_RIGHT;
  float availW = xDir - x0;
  float yCursor, cellW;
  int i;
  (void)agora;

  SDL_LockMutex(mtx());
  nTiles = gNTiles;
  cols = gGridCols;
  hasData = gHasData;
  inFlight = gInFlight;
  pressedId = gPressedId;
  if (nTiles > 0) memcpy(tiles, gTiles, (size_t)nTiles * sizeof *tiles);
  snprintf(errCopy, sizeof errCopy, "%s", gErrMsg);
  SDL_UnlockMutex(mtx());

  if (availW < 400.0f) availW = 400.0f;
  cols = clampInt(cols, DOM_COLS_MIN, DOM_COLS_MAX);

  if (!menu_pilula_titulo()) {
    TxtLinha titulo = txt_linha_corta(TXT_ILHA_TITULO, i18n("Domótica"), 246, 247, 250, 255, availW);
    txt_desenhar_alpha(titulo, x0, 56.0f, 1.0f);
    yCursor = 114.0f;
  } else {
    yCursor = 58.0f;
  }

  {
    const char *proxyUrl = ajustes_domotica_url();
    const char *subTxt = errCopy[0] ? errCopy
                       : (inFlight && !hasData) ? i18n("Carregando")
                       : (proxyUrl && proxyUrl[0]) ? proxyUrl
                       : i18n("Não configurado");
    int sr = errCopy[0] ? 235 : 156;
    int sg = errCopy[0] ? 112 : 160;
    int sb = errCopy[0] ? 112 : 172;
    TxtLinha sub = txt_linha_corta(TXT_AJ_ESTADO, subTxt, sr, sg, sb, 255, availW);
    txt_desenhar_alpha(sub, x0, yCursor, 1.0f);
    yCursor += 44.0f;
  }

  gGridTop = yCursor;
  gGridVisH = (NV_TELA_H - NV_MARGEM_Y) - gGridTop;
  if (gGridVisH < DOM_TILE_H) gGridVisH = DOM_TILE_H;

  if (nTiles == 0) {
    const char *msg = (!hasData && inFlight) ? i18n("Carregando")
                    : errCopy[0] ? errCopy
                    : i18n("Nenhum item configurado.");
    TxtLinha empty = txt_linha_corta(TXT_BODY, msg, 180, 184, 196, 255, availW);
    txt_desenhar_alpha(empty, x0, gGridTop + 16.0f, 1.0f);
    return;
  }

  cellW = (availW - DOM_GAP * (float)(cols - 1)) / (float)cols;
  gfx_recorte(x0 - 8.0f, gGridTop - 8.0f, availW + 16.0f, gGridVisH + 16.0f);

  for (i = 0; i < nTiles; i++) {
    const DomTile *t = &tiles[i];
    float rw = (float)t->colSpan * cellW + (float)(t->colSpan - 1) * DOM_GAP;
    float rh = (float)t->rowSpan * DOM_TILE_H + (float)(t->rowSpan - 1) * DOM_GAP;
    float rx = x0 + (float)t->col * (cellW + DOM_GAP);
    float ry = gGridTop + (float)t->row * (DOM_TILE_H + DOM_GAP) - gScrollY;
    GfxRect card = { rx, ry, rw, rh };
    float f = (i < DOM_TILE_MAX) ? gAnimFoco[i] : 0.0f;
    int emFoco = (t->kind == DOM_KIND_BTN && i == gFoco);

    if (ry + rh < gGridTop - 16.0f || ry > gGridTop + gGridVisH + 16.0f) continue;

    if (t->kind == DOM_KIND_HLINE) {
      gfx_cor((GfxRect){ card.x + 4.0f, card.y + card.h * 0.5f - 1.5f, card.w - 8.0f, 3.0f },
              0.5f, 1.0f, 1.0f, 1.0f, 0.18f);
      continue;
    }
    if (t->kind == DOM_KIND_VLINE) {
      gfx_cor((GfxRect){ card.x + card.w * 0.5f - 1.5f, card.y + 4.0f, 3.0f, card.h - 8.0f },
              0.5f, 1.0f, 1.0f, 1.0f, 0.18f);
      continue;
    }
    if (t->kind == DOM_KIND_TEXT) {
      TxtLinha txt = txt_linha_corta(TXT_HERO_SEC, t->label, 236, 239, 246, 255, card.w - 16.0f);
      txt_desenhar_alpha(txt, card.x + 8.0f, card.y + (card.h - (float)txt.h) * 0.5f, 1.0f);
      continue;
    }

    if (t->kind == DOM_KIND_BTN && ry + rh >= gGridTop && ry <= gGridTop + gGridVisH) {
      ponteiro_alvo(card.x, card.y, card.w, card.h, ponteiroTile, NULL, i, 0);
    }

    drawCard(t, card, emFoco, f, inFlight == 2 && pressedId == t->btnId, 0, 1.0f);
  }
  gfx_sem_recorte();
}

/* ---------------- Domotica panel inside the player ----------------
 * Same items as the full screen, reflowed to two columns (dompainel.h) in the
 * body of the player island (plrilha.h), over the running video. Data, polling
 * and commands are the ones of the screen; focus and scroll are its own. */
#define DP_LARG     820.0f
#define DP_PAD      40.0f
#define DP_TIT_H    72.0f
#define DP_PAD_BASE 28.0f
#define DP_OK_MS    700u      /* a held OK is one press, with or without key repeat */

static int     dpAberto, dpFoco = -1, dpOkPreso;
static Uint32  dpOkEm;
static float   dpAnim, dpScroll, dpFocoA[DOM_TILE_MAX];
static DomTile dpTiles[DOM_TILE_MAX];          /* UI-thread copy of gTiles */
static DomPainelItem dpItens[DOM_TILE_MAX];
static int     dpN, dpTemDados, dpOcupadoId = -1;
static float   dpAlt;
static char    dpErro[160];

static float dpLargura(void) {
  float max = NV_VTELA_W - NV_ILHA_MARGEM_D * 2.0f;
  return DP_LARG < max ? DP_LARG : max;
}
static float dpVisivelMax(void) {
  return NV_VTELA_H - NV_ILHA_Y - 64.0f - 48.0f - DP_TIT_H - DP_PAD_BASE;
}
static float dpVisivel(void) {
  float max = dpVisivelMax(), h = dpN > 0 ? dpAlt : 72.0f;
  return h < max ? h : max;
}

/* Copies the shared data and keeps the focus on the same item across refreshes. */
static void dpSincronizar(void) {
  DomTile antes;
  DomPainelEnt ent[DOM_TILE_MAX];
  int temAntes = dpFoco >= 0 && dpFoco < dpN, i, n, cols;
  if (temAntes) antes = dpTiles[dpItens[dpFoco].src];
  SDL_LockMutex(mtx());
  n = gNTiles;
  cols = gGridCols;
  if (n > 0) memcpy(dpTiles, gTiles, (size_t)n * sizeof *dpTiles);
  dpTemDados = gHasData;
  dpOcupadoId = gInFlight == 2 ? gPressedId : -1;
  snprintf(dpErro, sizeof dpErro, "%s", gErrMsg);
  gPendingErrToast = 0;       /* shown in the panel itself */
  SDL_UnlockMutex(mtx());
  for (i = 0; i < n; i++) {
    ent[i].kind = dpTiles[i].kind;
    ent[i].wide = dpTiles[i].colSpan * 2 > cols;
  }
  dpN = dompainel_montar(ent, n, dpLargura() - DP_PAD * 2.0f, dpItens, &dpAlt);
#define DP_MESMO(j) (dompainel_cartao(dpItens[j].kind) && dpTiles[dpItens[j].src].kind == antes.kind && \
                     dpTiles[dpItens[j].src].btnId == antes.btnId && \
                     (antes.kind == DOM_KIND_BTN || !strcmp(dpTiles[dpItens[j].src].label, antes.label)))
  if (temAntes && !(dpFoco < dpN && DP_MESMO(dpFoco))) {
    dpFoco = -1;
    for (i = 0; i < dpN; i++) if (DP_MESMO(i)) { dpFoco = i; break; }
  } else if (!temAntes) dpFoco = -1;
#undef DP_MESMO
  if (dpFoco < 0) for (i = 0; i < dpN; i++) if (dpItens[i].kind == DP_BTN) { dpFoco = i; break; }
  if (dpFoco < 0) for (i = 0; i < dpN; i++) if (dompainel_cartao(dpItens[i].kind)) { dpFoco = i; break; }
}

void domotica_painel_abrir(void) {
  if (dpAberto || !ajustes_domotica_url()[0]) return;
  domotica_iniciar();         /* fresh state: never act on an old ON/OFF */
  dpAberto = 1;
  dpN = 0; dpFoco = -1; dpScroll = 0.0f; dpErro[0] = 0;
  memset(dpFocoA, 0, sizeof dpFocoA);
  dpOkPreso = 1;              /* the OK that opened the panel is still down */
  dpOkEm = SDL_GetTicks();
}
int  domotica_painel_aberto(void) { return dpAberto; }
void domotica_painel_fechar(void) { dpAberto = 0; }

static void dpAcionar(void) {
  const DomTile *t;
  int ocupado;
  if (dpFoco < 0 || dpFoco >= dpN) return;
  t = &dpTiles[dpItens[dpFoco].src];
  if (t->kind != DOM_KIND_BTN) return;
  SDL_LockMutex(mtx());
  ocupado = gInFlight == 2;   /* one command at a time: a toggle sent twice undoes itself */
  SDL_UnlockMutex(mtx());
  if (!ocupado) dispatchRequest(1, t->btnId);
}

void domotica_painel_evento(const SDL_Event *e) {
  SDL_Keycode k;
  int sc, ok, v = -1;
  if (!e || (e->type != SDL_KEYDOWN && e->type != SDL_KEYUP)) return;
  k = e->key.keysym.sym;
  sc = e->key.keysym.scancode;
  ok = k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SELECT || k == SDLK_SPACE;
  if (e->type == SDL_KEYUP) { if (ok) dpOkPreso = 0; return; }
  if (sc == NV_SCANCODE_BACK || k == SDLK_AC_BACK || k == SDLK_ESCAPE ||
      k == SDLK_BACKSPACE || k == SDLK_DELETE) {
    dpAberto = 0;
    return;
  }
  if (ok) {
    Uint32 agora = SDL_GetTicks();
    /* A lost KEYUP must not lock the panel: a pause in the OKs also releases it. */
    int solto = !dpOkPreso || (!e->key.repeat && agora - dpOkEm > DP_OK_MS);
    dpOkPreso = 1;
    dpOkEm = agora;
    if (solto && !e->key.repeat) dpAcionar();
    return;
  }
  dpOkPreso = 0;
  if (k == SDLK_LEFT) v = dompainel_vizinho(dpItens, dpN, dpFoco, -1, 0);
  else if (k == SDLK_RIGHT) v = dompainel_vizinho(dpItens, dpN, dpFoco, 1, 0);
  else if (k == SDLK_UP) v = dompainel_vizinho(dpItens, dpN, dpFoco, 0, -1);
  else if (k == SDLK_DOWN) v = dompainel_vizinho(dpItens, dpN, dpFoco, 0, 1);
  if (v >= 0) dpFoco = v;
}

void domotica_painel_atualizar(float dt, Uint32 agora) {
  int i;
  float vis, max, alvo;
  if (dpAberto && (!player_aberto() || player_mini_ativo() || player_retido())) dpAberto = 0;
  dpAnim = anim_mola(dpAnim, dpAberto ? 1.0f : 0.0f, dt, dpAberto ? NV_MOLA_FOCO : NV_MOLA_DESFOCO);
  if (!dpAberto) return;
  pollStep(agora);
  dpSincronizar();
  for (i = 0; i < DOM_TILE_MAX; i++)
    dpFocoA[i] = anim_mola(dpFocoA[i], i == dpFoco ? 1.0f : 0.0f, dt, NV_MOLA_FOCO);
  vis = dpVisivel();
  max = dpAlt > vis ? dpAlt - vis : 0.0f;
  alvo = dpScroll;
  if (dpFoco >= 0 && dpFoco < dpN) {
    const DomPainelItem *it = &dpItens[dpFoco];
    float folga = DP_SEC_H + DP_GAP;      /* the heading above stays in sight */
    if (it->y - folga < alvo) alvo = it->y - folga;
    if (it->y + it->h > alvo + vis) alvo = it->y + it->h - vis;
  }
  if (alvo > max) alvo = max;
  if (alvo < 0.0f) alvo = 0.0f;
  dpScroll = ajustes_animacoes_reduzidas() ? alvo : anim_mola(dpScroll, alvo, dt, NV_MOLA_FOCO);
}

static void dpPonteiroItem(int i, int b) { (void)b; if (i >= 0 && i < dpN) dpFoco = i; }
static void dpPonteiroFora(int a, int b) { (void)a; (void)b; dpAberto = 0; }

static void dpCorpo(GfxRect c, float a, void *u) {
  GfxRect ilha = { c.x, c.y - 64.0f, c.w, c.h + 64.0f };
  float x0 = c.x + DP_PAD, w = c.w - DP_PAD * 2.0f, topo = c.y + DP_TIT_H, vis = dpVisivel();
  int i, ptr = dpAberto && a > 0.5f && ponteiro_ativo();
  TxtLinha tit;
  (void)u;
  plrilha_rect(&ilha);
  if (ptr) {
    ponteiro_alvo(0, 0, NV_VTELA_W, NV_VTELA_H, NULL, dpPonteiroFora, 0, 0);
    ponteiro_alvo(ilha.x, ilha.y, ilha.w, ilha.h, NULL, NULL, 0, 0);
  }
  tit = txt_linha(TXT_ILHA_PERGUNTA, i18n("Domótica"), 243, 242, 239, 255);
  txt_desenhar_alpha(tit, x0, c.y + 16.0f, a);
  if (dpErro[0]) {
    TxtLinha er = txt_linha_corta(TXT_ILHA_TEXTO, dpErro, 240, 128, 128, 255, w - (float)tit.w - 28.0f);
    txt_desenhar_alpha(er, x0 + w - (float)er.w, c.y + 16.0f + ((float)tit.h - (float)er.h) * 0.5f, a);
  }
  if (!dpN) {
    if (!dpErro[0])
      txt_desenhar_alpha(txt_linha_corta(TXT_ILHA_TEXTO, i18n(dpTemDados ? "Nenhum item configurado." : "Carregando"),
                                         196, 198, 204, 255, w), x0, topo + 12.0f, a);
    return;
  }
  /* 8 px of slack for the focus ring, never past the (still growing) island. */
  { float y0 = topo - 8.0f, y1 = topo + vis + 8.0f, fim = ilha.y + ilha.h;
    if (y1 > fim) y1 = fim;
    if (y1 <= y0) return;
    gfx_recorte(c.x, y0, c.w, y1 - y0); }
  for (i = 0; i < dpN; i++) {
    const DomPainelItem *it = &dpItens[i];
    const DomTile *t = &dpTiles[it->src];
    GfxRect r = { x0 + it->x, topo + it->y - dpScroll, it->w, it->h };
    if (r.y + r.h < topo - 8.0f || r.y > topo + vis + 8.0f) continue;
    if (it->kind == DP_TEXT) {
      TxtLinha l = txt_linha_corta(TXT_G26B, t->label, 236, 239, 246, 255, r.w);
      float fx = r.x + (float)l.w + 20.0f;
      txt_desenhar_alpha(l, r.x, r.y + (r.h - (float)l.h) * 0.5f, a);
      if (fx < r.x + r.w) gfx_cor((GfxRect){ fx, r.y + r.h * 0.5f - 1.0f, r.x + r.w - fx, 2.0f }, 0.0f, 1, 1, 1, 0.16f * a);
    } else if (it->kind == DP_HLINE) {
      gfx_cor(r, 0.0f, 1, 1, 1, 0.16f * a);
    } else {
      float py = r.y < topo ? topo : r.y, pb = r.y + r.h > topo + vis ? topo + vis : r.y + r.h;
      drawCard(t, r, i == dpFoco, dpFocoA[i], t->kind == DOM_KIND_BTN && t->btnId == dpOcupadoId, 1, a);
      if (ptr && pb > py) ponteiro_alvo(r.x, py, r.w, pb - py, dpPonteiroItem, NULL, i, 0);
    }
  }
  gfx_recorte(ilha.x, ilha.y, ilha.w, ilha.h);
}

void domotica_painel_desenhar(void) {
  ESCALA_INI();
  if (dpAnim > 0.005f)
    gfx_veu_css((GfxRect){ 0, 0, NV_VTELA_W, NV_VTELA_H }, plrilha_direita() ? 3 : 2, 1.38f, 1.0f, 0.42f * dpAnim);
  if (dpAberto) {             /* closing: the island shrinks with the last body */
    PlrIlhaPedido p;
    memset(&p, 0, sizeof p);
    p.w = dpLargura();
    p.h = DP_TIT_H + dpVisivel() + DP_PAD_BASE;
    p.corpo = dpCorpo;
    p.video = 1;
    plrilha_pedir(&p);
  }
  ESCALA_FIM();
}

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
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOM_INFO_MAX        12
#define DOM_BTN_MAX         32
#define DOM_TIMEOUT_MS      3000u
#define DOM_REFRESH_MS      5000u
#define DOM_ROW_H           84.0f
#define DOM_ROW_GAP         12.0f
#define DOM_CARD_H          118.0f
#define DOM_CARD_GAP        16.0f

typedef struct {
  char label[96];
  char value[96];
} DomInfo;

typedef struct {
  int  id;
  char label[96];
  char state[32];
} DomBtn;

typedef struct {
  uint64_t gen;
  int      isPress;
  int      btnId;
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
static DomInfo  gInfos[DOM_INFO_MAX];
static int      gNInfos = 0;
static DomBtn   gBtns[DOM_BTN_MAX];
static int      gNBtns = 0;
static char     gErrMsg[160];

static int   gFoco = 0;
static int   gSair = 0;
static int   gPediuRelogio = 0;
static float gScrollY = 0.0f;
static float gAnimFoco[DOM_BTN_MAX];
static float gListTop = 340.0f;
static float gListH = 620.0f;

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

static int parseBody(const char *body, size_t len,
                     DomInfo *infos, int *nInfos,
                     DomBtn *btns, int *nBtns) {
  int ni = 0, nb = 0;
  const char *p = body, *end = body + len;
  while (p < end) {
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    const char *lineEnd = nl ? nl : end;
    if (lineEnd > p) {
      const char *p1 = memchr(p, '|', (size_t)(lineEnd - p));
      if (p1) {
        size_t tagLen = (size_t)(p1 - p);
        if (tagLen == 4 && memcmp(p, "INFO", 4) == 0 && ni < DOM_INFO_MAX) {
          const char *p2 = memchr(p1 + 1, '|', (size_t)(lineEnd - (p1 + 1)));
          if (p2) {
            trimCopy(infos[ni].label, sizeof infos[ni].label, p1 + 1, (size_t)(p2 - (p1 + 1)));
            trimCopy(infos[ni].value, sizeof infos[ni].value, p2 + 1, (size_t)(lineEnd - (p2 + 1)));
            if (infos[ni].label[0] || infos[ni].value[0]) ni++;
          }
        } else if (tagLen == 3 && memcmp(p, "BTN", 3) == 0 && nb < DOM_BTN_MAX) {
          const char *p2 = memchr(p1 + 1, '|', (size_t)(lineEnd - (p1 + 1)));
          const char *p3 = p2 ? memchr(p2 + 1, '|', (size_t)(lineEnd - (p2 + 1))) : NULL;
          if (p2 && p3) {
            char idBuf[24];
            trimCopy(idBuf, sizeof idBuf, p1 + 1, (size_t)(p2 - (p1 + 1)));
            btns[nb].id = atoi(idBuf);
            trimCopy(btns[nb].label, sizeof btns[nb].label, p2 + 1, (size_t)(p3 - (p2 + 1)));
            trimCopy(btns[nb].state, sizeof btns[nb].state, p3 + 1, (size_t)(lineEnd - (p3 + 1)));
            if (btns[nb].label[0]) nb++;
          }
        }
      }
    }
    p = nl ? nl + 1 : end;
  }
  *nInfos = ni;
  *nBtns = nb;
  return (ni > 0 || nb > 0);
}

static void *workerThread(void *arg) {
  static const char *const HDRS[] = { "Cache-Control: no-store", NULL };
  DomReq *req = (DomReq *)arg;
  RedePedido p;
  RedeResposta r;
  DomInfo infos[DOM_INFO_MAX];
  DomBtn btns[DOM_BTN_MAX];
  int ni = 0, nb = 0, ok = 0;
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
    parseBody(r.corpo, r.n_corpo, infos, &ni, btns, &nb);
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
      int prevId = (gFoco >= 0 && gFoco < gNBtns) ? gBtns[gFoco].id : -1;
      memcpy(gInfos, infos, (size_t)ni * sizeof *infos);
      gNInfos = ni;
      memcpy(gBtns, btns, (size_t)nb * sizeof *btns);
      gNBtns = nb;
      gHasData = 1;
      gErrMsg[0] = 0;
      if (prevId >= 0) {
        int i;
        for (i = 0; i < gNBtns; i++) {
          if (gBtns[i].id == prevId) { gFoco = i; break; }
        }
      }
      if (gFoco >= gNBtns) gFoco = gNBtns > 0 ? gNBtns - 1 : 0;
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
    gNInfos = 0;
    gNBtns = 0;
    snprintf(gErrMsg, sizeof gErrMsg, "%s", i18n("Não configurado"));
    SDL_UnlockMutex(mtx());
    return;
  }

  req = (DomReq *)calloc(1, sizeof *req);
  if (!req) return;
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
  gNInfos = 0;
  gNBtns = 0;
  gErrMsg[0] = 0;
  gPendingErrToast = 0;
  gLastDoneMs = 0;
  gNeedInitial = 1;
  SDL_UnlockMutex(mtx());

  gFoco = 0;
  gSair = 0;
  gPediuRelogio = 0;
  gScrollY = 0.0f;
  for (i = 0; i < DOM_BTN_MAX; i++) gAnimFoco[i] = 0.0f;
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

void domotica_evento(const SDL_Event *e) {
  int nBtns, pressId = -1;
  SDL_Keycode k;
  int sc;

  gPediuRelogio = 0;
  if (!e || e->type != SDL_KEYDOWN) return;
  k = e->key.keysym.sym;
  sc = e->key.keysym.scancode;

  SDL_LockMutex(mtx());
  nBtns = gNBtns;
  if (gFoco >= nBtns) gFoco = nBtns > 0 ? nBtns - 1 : 0;
  if (gFoco >= 0 && gFoco < nBtns) pressId = gBtns[gFoco].id;
  SDL_UnlockMutex(mtx());

  if (sc == NV_SCANCODE_BACK || k == SDLK_AC_BACK || k == SDLK_ESCAPE ||
      k == SDLK_BACKSPACE || k == SDLK_DELETE || k == SDLK_LEFT) {
    gSair = 1;
    return;
  }

  switch (k) {
    case SDLK_UP:
      if (gFoco > 0) gFoco--;
      else gPediuRelogio = 1;
      break;
    case SDLK_DOWN:
      if (gFoco + 1 < nBtns) gFoco++;
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
      if (nBtns > 0 && pressId >= 0) dispatchRequest(1, pressId);
      break;
    default:
      break;
  }
}

void domotica_atualizar(float dt, Uint32 agora) {
  int nBtns = 0, inFlight = 0, needInit = 0, errToast = 0;
  char errCopy[160] = "";
  Uint32 lastDone = 0;
  int i;
  float passo, visH, alvo, maxScroll;

  SDL_LockMutex(mtx());
  nBtns = gNBtns;
  inFlight = gInFlight;
  needInit = gNeedInitial;
  lastDone = gLastDoneMs;
  if (gPendingErrToast) {
    errToast = 1;
    gPendingErrToast = 0;
    snprintf(errCopy, sizeof errCopy, "%s", gErrMsg);
  }
  SDL_UnlockMutex(mtx());

  if (errToast && errCopy[0]) {
    ilha_avisar("domotica", ILHA_ERRO, "aj_house", errCopy, 4000u, 0);
  }

  if (!inFlight) {
    if (needInit || (lastDone != 0 && (Uint32)(agora - lastDone) >= DOM_REFRESH_MS)) {
      dispatchRequest(0, -1);
    }
  }

  if (gFoco >= nBtns) gFoco = nBtns > 0 ? nBtns - 1 : 0;
  for (i = 0; i < nBtns && i < DOM_BTN_MAX; i++) {
    gAnimFoco[i] = anim_mola(gAnimFoco[i], i == gFoco ? 1.0f : 0.0f, dt, NV_MOLA_FOCO);
  }

  passo = DOM_ROW_H + DOM_ROW_GAP;
  visH = gListH > DOM_ROW_H ? gListH : DOM_ROW_H;
  alvo = (float)gFoco * passo;
  if (alvo + DOM_ROW_H - gScrollY > visH) gScrollY = alvo + DOM_ROW_H - visH;
  if (alvo - gScrollY < 0.0f) gScrollY = alvo;
  maxScroll = nBtns > 0 ? (float)nBtns * passo - DOM_ROW_GAP - visH : 0.0f;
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

static void ponteiroBtn(int i, int b) {
  (void)b;
  if (i >= 0 && i < gNBtns) gFoco = i;
}

static int eqState(const char *s, const char *target) {
  while (*s && *target) {
    char a = *s++;
    char b = *target++;
    if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
    if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
    if (a != b) return 0;
  }
  return *s == 0 && *target == 0;
}

void domotica_desenhar(Uint32 agora) {
  DomInfo infos[DOM_INFO_MAX];
  DomBtn btns[DOM_BTN_MAX];
  int nInfos, nBtns, hasData, inFlight, pressedId;
  char errCopy[160];
  float x0 = ajustes_conteudo_x();
  float xDir = NV_TELA_W - NV_LEGACY_CONTENT_RIGHT;
  float availW = xDir - x0;
  float yCursor;
  float ar, ag, ab;
  int vidro = ajustes_vidro();
  int i;
  (void)agora;

  SDL_LockMutex(mtx());
  nInfos = gNInfos;
  nBtns = gNBtns;
  hasData = gHasData;
  inFlight = gInFlight;
  pressedId = gPressedId;
  if (nInfos > 0) memcpy(infos, gInfos, (size_t)nInfos * sizeof *infos);
  if (nBtns > 0) memcpy(btns, gBtns, (size_t)nBtns * sizeof *btns);
  snprintf(errCopy, sizeof errCopy, "%s", gErrMsg);
  SDL_UnlockMutex(mtx());

  if (availW < 400.0f) availW = 400.0f;
  ajustes_acento(&ar, &ag, &ab);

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

  if (nInfos > 0) {
    int perRow = nInfos <= 4 ? nInfos : 4;
    int rows = (nInfos + perRow - 1) / perRow;
    int r;
    for (r = 0; r < rows; r++) {
      int start = r * perRow;
      int count = nInfos - start;
      float cardW;
      int c;
      if (count > perRow) count = perRow;
      cardW = (availW - DOM_CARD_GAP * (float)(count - 1)) / (float)count;
      for (c = 0; c < count; c++) {
        const DomInfo *inf = &infos[start + c];
        GfxRect card = {
          x0 + (float)c * (cardW + DOM_CARD_GAP),
          yCursor,
          cardW,
          DOM_CARD_H
        };
        float raio = 22.0f / DOM_CARD_H;
        float pad = 22.0f;
        TxtLinha lbl, val;
        if (vidro) {
          gfx_vidro_chip(card, raio, 0.08f, 1.0f);
        } else {
          gfx_cor(card, raio, 0.12f, 0.13f, 0.16f, 0.92f);
          gfx_anel(card, raio, 1.0f, 1.0f, 1.0f, 1.0f, 0.08f);
        }
        lbl = txt_linha_corta(TXT_ILHA_SUB, inf->label, 174, 178, 190, 255, cardW - 2.0f * pad);
        txt_desenhar_alpha(lbl, card.x + pad, card.y + 20.0f, 1.0f);
        val = txt_linha_corta(TXT_AJ_INSP, inf->value, 246, 247, 250, 255, cardW - 2.0f * pad);
        txt_desenhar_alpha(val, card.x + pad, card.y + 52.0f, 1.0f);
      }
      yCursor += DOM_CARD_H + DOM_CARD_GAP;
    }
    yCursor += 10.0f;
  }

  gListTop = yCursor;
  gListH = (NV_TELA_H - NV_MARGEM_Y) - gListTop;
  if (gListH < DOM_ROW_H) gListH = DOM_ROW_H;

  if (nBtns == 0) {
    const char *msg = (!hasData && inFlight) ? i18n("Carregando")
                    : errCopy[0] ? errCopy
                    : i18n("Nenhum item configurado.");
    TxtLinha empty = txt_linha_corta(TXT_BODY, msg, 180, 184, 196, 255, availW);
    txt_desenhar_alpha(empty, x0, gListTop + 16.0f, 1.0f);
    return;
  }

  gfx_recorte(x0 - 8.0f, gListTop - 8.0f, availW + 16.0f, gListH + 16.0f);
  for (i = 0; i < nBtns; i++) {
    const DomBtn *b = &btns[i];
    float ry = gListTop + (float)i * (DOM_ROW_H + DOM_ROW_GAP) - gScrollY;
    GfxRect row = { x0, ry, availW, DOM_ROW_H };
    float raio = 18.0f / DOM_ROW_H;
    float f = (i < DOM_BTN_MAX) ? gAnimFoco[i] : 0.0f;
    int emFoco = (i == gFoco);
    int isOn = eqState(b->state, "ON");
    int isAttiva = eqState(b->state, "ATTIVA") || eqState(b->state, "ACTIVE");
    int busyBtn = (inFlight == 2 && pressedId == b->id);
    const char *badgeTxt = busyBtn ? "..." : b->state;
    float pr, pg, pb, pa;
    float badgeW, badgeH = 42.0f;
    GfxRect pill;
    TxtLinha lNome, lBadge;

    if (ry + DOM_ROW_H < gListTop - 16.0f || ry > gListTop + gListH + 16.0f) continue;

    if (ry + DOM_ROW_H >= gListTop && ry <= gListTop + gListH)
      ponteiro_alvo(row.x, row.y, row.w, row.h, ponteiroBtn, NULL, i, 0);

    if (vidro) {
      gfx_vidro_chip(row, raio, emFoco ? 0.16f : 0.08f, 1.0f);
      if (f > 0.01f) gfx_cor(row, raio, 1.0f, 1.0f, 1.0f, 0.08f * f);
    } else {
      float bgR = emFoco ? 0.19f : 0.12f;
      float bgG = emFoco ? 0.21f : 0.13f;
      float bgB = emFoco ? 0.26f : 0.16f;
      gfx_cor(row, raio, bgR, bgG, bgB, 0.94f);
    }

    if (emFoco || f > 0.05f) {
      float al = emFoco ? 1.0f : f;
      if (vidro && !ajustes_foco_acento()) {
        gfx_anel_fora(row, raio, 2.0f, 2.5f, 1.0f, 1.0f, 1.0f, 0.92f * al);
      } else {
        gfx_anel_fora(row, raio, 2.0f, 3.0f, ar, ag, ab, al);
      }
    } else {
      gfx_anel(row, raio, 1.0f, 1.0f, 1.0f, 1.0f, 0.07f);
    }

    if (isOn) {
      pr = 0.14f; pg = 0.72f; pb = 0.40f; pa = 0.95f;
    } else if (isAttiva) {
      pr = ar; pg = ag; pb = ab; pa = 0.92f;
    } else {
      pr = 1.0f; pg = 1.0f; pb = 1.0f; pa = 0.12f;
    }

    {
      int bw = txt_largura(TXT_AJ_CHIP, badgeTxt);
      badgeW = (float)bw + 34.0f;
      if (badgeW < 88.0f) badgeW = 88.0f;
    }
    pill = (GfxRect){
      row.x + row.w - 22.0f - badgeW,
      row.y + (row.h - badgeH) * 0.5f,
      badgeW,
      badgeH
    };
    gfx_cor(pill, 0.5f, pr, pg, pb, pa);

    lBadge = txt_linha(TXT_AJ_CHIP, badgeTxt,
                       (isOn || isAttiva) ? 255 : 210,
                       (isOn || isAttiva) ? 255 : 213,
                       (isOn || isAttiva) ? 255 : 220, 255);
    txt_desenhar_alpha(lBadge,
                       pill.x + (pill.w - (float)lBadge.w) * 0.5f,
                       pill.y + (pill.h - (float)lBadge.h) * 0.5f,
                       1.0f);

    lNome = txt_linha_corta(TXT_BODY, b->label,
                            emFoco ? 255 : 232,
                            emFoco ? 255 : 234,
                            emFoco ? 255 : 238,
                            255,
                            row.w - badgeW - 72.0f);
    txt_desenhar_alpha(lNome, row.x + 26.0f, row.y + (row.h - (float)lNome.h) * 0.5f, 1.0f);
  }
  gfx_sem_recorte();
}

// Interface graphique de NolekStore : rendu SDL2 (cartes, panneau de details,
// onglets, fenetres modales, notifications).
#include "ui.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>

// ---------------------------------------------------------------- mise en page

#define GRID_X   40
#define GRID_Y   116
#define CARD_W   240
#define CARD_H   250
#define GAP      20
#define VIS_ROWS 2
#define PANEL_X  840
#define PANEL_Y  116
#define PANEL_W  400
#define PANEL_H  520
#define FOOTER_Y 656

// ---------------------------------------------------------------- couleurs

typedef SDL_Color Col;
#define RGB(r, g, b)      ((Col){r, g, b, 255})
#define RGBA(r, g, b, a)  ((Col){r, g, b, a})

static const Col C_BG_TOP   = RGB(18, 20, 30);
static const Col C_BG_BOT   = RGB(9, 10, 15);
static const Col C_PANEL    = RGB(23, 27, 38);
static const Col C_CARD     = RGB(26, 31, 44);
static const Col C_CARD_SEL = RGB(34, 40, 57);
static const Col C_LINE     = RGB(36, 42, 58);
static const Col C_CHIP     = RGB(38, 44, 61);
static const Col C_TEXT     = RGB(241, 243, 248);
static const Col C_TEXT2    = RGB(201, 207, 220);
static const Col C_MUTED    = RGB(139, 147, 167);
static const Col C_ACCENT   = RGB(124, 92, 255);
static const Col C_ACCENT2  = RGB(0, 194, 255);
static const Col C_ACCENT_L = RGB(176, 160, 255);
static const Col C_OK       = RGB(46, 204, 113);
static const Col C_WARN     = RGB(255, 169, 77);
static const Col C_INFO     = RGB(77, 208, 255);
static const Col C_DANGER   = RGB(255, 92, 108);
static const Col C_GLYPH    = RGB(233, 236, 243);
static const Col C_GLYPH_TX = RGB(20, 22, 30);

static const Col PALETTE[][2] = {
    {{255, 107, 107, 255}, {255, 169, 77, 255}},
    {{124, 92, 255, 255}, {0, 194, 255, 255}},
    {{46, 204, 113, 255}, {0, 184, 148, 255}},
    {{253, 121, 168, 255}, {162, 155, 254, 255}},
    {{9, 132, 227, 255}, {116, 185, 255, 255}},
    {{225, 112, 85, 255}, {253, 203, 110, 255}},
};

// ---------------------------------------------------------------- etat interne

enum { F_TITLE, F_H, F_CARD, F_BODY, F_BODYB, F_SMALL, F_SMALLB, F_BIG, F_GLYPH, F_COUNT };
static const int FONT_PX[F_COUNT]   = {30, 26, 21, 19, 19, 16, 16, 64, 15};
static const int FONT_BOLD[F_COUNT] = {1, 1, 1, 0, 1, 0, 1, 1, 1};

static SDL_Renderer *R;
static TTF_Font *g_font[F_COUNT];
static SDL_Texture *t_circle, *t_corner, *t_glow, *t_logo;
static Uint32 g_frame;

static SDL_Rect hit_cards[64];
static int hit_card_idx[64], hit_ncards;
static SDL_Rect hit_tabs[TAB_COUNT], hit_action, hit_ok, hit_cancel;

// ---------------------------------------------------------------- cache de textes

typedef struct {
    int font, wrap;
    Uint32 rgb;
    char *str;
    SDL_Texture *tex;
    int w, h;
    Uint32 used;
} TextEntry;

#define CACHE_N 384
static TextEntry g_cache[CACHE_N];

static TextEntry *text_get(int font, const char *str, Col c, int wrap) {
    if (!str || !*str) return NULL;
    Uint32 rgb = (c.r << 16) | (c.g << 8) | c.b;
    TextEntry *free_e = NULL, *old = &g_cache[0];
    for (int i = 0; i < CACHE_N; i++) {
        TextEntry *e = &g_cache[i];
        if (!e->str) { if (!free_e) free_e = e; continue; }
        if (e->font == font && e->wrap == wrap && e->rgb == rgb && strcmp(e->str, str) == 0) {
            e->used = g_frame;
            return e;
        }
        if (e->used < old->used) old = e;
    }
    TextEntry *e = free_e ? free_e : old;
    if (e->str) { free(e->str); SDL_DestroyTexture(e->tex); e->str = NULL; e->tex = NULL; }

    Col full = {c.r, c.g, c.b, 255};
    SDL_Surface *s = wrap > 0 ? TTF_RenderUTF8_Blended_Wrapped(g_font[font], str, full, wrap)
                              : TTF_RenderUTF8_Blended(g_font[font], str, full);
    if (!s) return NULL;
    e->tex = SDL_CreateTextureFromSurface(R, s);
    e->w = s->w;
    e->h = s->h;
    SDL_FreeSurface(s);
    e->font = font;
    e->wrap = wrap;
    e->rgb = rgb;
    e->str = strdup(str);
    e->used = g_frame;
    return e;
}

static int text_w(int font, const char *str) {
    int w = 0, h = 0;
    if (str && *str) TTF_SizeUTF8(g_font[font], str, &w, &h);
    return w;
}

// Raccourcit avec "..." pour tenir dans maxw (coupe sur une frontiere UTF-8).
static const char *ellipsize(int font, const char *str, int maxw, char *buf, size_t n) {
    if (maxw <= 0 || text_w(font, str) <= maxw) return str;
    size_t len = strlen(str);
    if (len >= n - 4) len = n - 4;
    while (len > 0) {
        len--;
        while (len > 0 && ((unsigned char)str[len] & 0xC0) == 0x80) len--;
        memcpy(buf, str, len);
        strcpy(buf + len, "...");
        if (text_w(font, buf) <= maxw) return buf;
    }
    return "...";
}

enum { AL_LEFT, AL_CENTER, AL_RIGHT };

// Dessine un texte ; y = haut du texte. Renvoie la largeur dessinee.
static int text(int font, const char *str, int x, int y, Col c, int align, int maxw) {
    char buf[256];
    str = ellipsize(font, str, maxw, buf, sizeof(buf));
    TextEntry *e = text_get(font, str, c, 0);
    if (!e) return 0;
    if (align == AL_CENTER) x -= e->w / 2;
    else if (align == AL_RIGHT) x -= e->w;
    SDL_SetTextureAlphaMod(e->tex, c.a);
    SDL_Rect d = {x, y, e->w, e->h};
    SDL_RenderCopy(R, e->tex, NULL, &d);
    return e->w;
}

static void text_wrapped(int font, const char *str, int x, int y, Col c, int wrap, int maxh) {
    TextEntry *e = text_get(font, str, c, wrap);
    if (!e) return;
    int h = e->h < maxh ? e->h : maxh;
    SDL_Rect s = {0, 0, e->w, h}, d = {x, y, e->w, h};
    SDL_SetTextureAlphaMod(e->tex, c.a);
    SDL_RenderCopy(R, e->tex, &s, &d);
}

// ---------------------------------------------------------------- primitives

static SDL_Texture *make_tex(int size, int kind) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_RGBA32);
    Uint32 *px = s->pixels;
    float c = size / 2.0f;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float d = sqrtf((x + 0.5f - c) * (x + 0.5f - c) + (y + 0.5f - c) * (y + 0.5f - c));
            float a;
            if (kind == 2) {  // halo doux
                a = 1.0f - d / c;
                a = a < 0 ? 0 : a * a;
            } else {
                a = c - d + 0.5f;  // bord anti-aliase
                a = a < 0 ? 0 : a > 1 ? 1 : a;
                if (kind == 1) a = 1.0f - a;  // coin inverse (masque)
            }
            Uint8 *p = (Uint8 *)&px[y * size + x];
            p[0] = p[1] = p[2] = 255;
            p[3] = (Uint8)(a * 255);
        }
    }
    SDL_Texture *t = SDL_CreateTextureFromSurface(R, s);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_FreeSurface(s);
    return t;
}

static void tint(SDL_Texture *t, Col c) {
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
}

static void corners(SDL_Texture *t, int x, int y, int w, int h, int r) {
    SDL_Rect s[4] = {{0, 0, 64, 64}, {64, 0, 64, 64}, {0, 64, 64, 64}, {64, 64, 64, 64}};
    SDL_Rect d[4] = {{x, y, r, r}, {x + w - r, y, r, r}, {x, y + h - r, r, r}, {x + w - r, y + h - r, r, r}};
    for (int i = 0; i < 4; i++) SDL_RenderCopy(R, t, &s[i], &d[i]);
}

static void fill_rect(int x, int y, int w, int h, Col c) {
    SDL_SetRenderDrawColor(R, c.r, c.g, c.b, c.a);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(R, &rc);
}

static void fill_rrect(int x, int y, int w, int h, int r, Col c) {
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fill_rect(x + r, y, w - 2 * r, r, c);
    fill_rect(x, y + r, w, h - 2 * r, c);
    fill_rect(x + r, y + h - r, w - 2 * r, r, c);
    tint(t_circle, c);
    corners(t_circle, x, y, w, h, r);
}

// Arrondit les coins de ce qui vient d'etre dessine en peignant la couleur du fond.
static void mask_corners(int x, int y, int w, int h, int r, Col bg) {
    tint(t_corner, bg);
    corners(t_corner, x, y, w, h, r);
}

static void gradient(int x, int y, int w, int h, Col a, Col b, bool vertical) {
    SDL_Vertex v[4] = {
        {{x, y}, a, {0, 0}},
        {{x + w, y}, vertical ? a : b, {0, 0}},
        {{x + w, y + h}, b, {0, 0}},
        {{x, y + h}, vertical ? b : a, {0, 0}},
    };
    int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(R, NULL, v, 4, idx, 6);
}

static void glow(int cx, int cy, int radius, Col c) {
    tint(t_glow, c);
    SDL_Rect d = {cx - radius, cy - radius, radius * 2, radius * 2};
    SDL_RenderCopy(R, t_glow, NULL, &d);
}

static Col with_alpha(Col c, int a) { c.a = (Uint8)(a < 0 ? 0 : a > 255 ? 255 : a); return c; }

// Pastille de bouton facon Switch (A, B, X, Y, +, L, R). Renvoie sa largeur.
static int glyph(int x, int cy, const char *label) {
    int d = 26, w = strlen(label) > 1 || label[0] == 'L' || label[0] == 'R' ? 34 : d;
    fill_rrect(x, cy - d / 2, w, d, d / 2, C_GLYPH);
    text(F_GLYPH, label, x + w / 2, cy - TTF_FontHeight(g_font[F_GLYPH]) / 2, C_GLYPH_TX, AL_CENTER, 0);
    return w;
}

// Icone d'appli (texture ou icone generee), coins arrondis sur fond bg.
static void app_icon(const UiApp *a, int x, int y, int size, Col bg) {
    int r = size * 22 / 100;
    if (a && a->icon) {
        SDL_Rect d = {x, y, size, size};
        SDL_RenderCopy(R, a->icon, NULL, &d);
    } else {
        unsigned h = 0;
        for (const char *p = a ? a->id : "?"; *p; p++) h = h * 31 + (unsigned char)*p;
        const Col *pal = PALETTE[h % (sizeof(PALETTE) / sizeof(PALETTE[0]))];
        gradient(x, y, size, size, pal[0], pal[1], true);
        char letter[2] = {a && a->name[0] ? a->name[0] : '?', 0};
        int fh = TTF_FontHeight(g_font[F_BIG]);
        SDL_Rect clip = {x, y, size, size};
        SDL_RenderSetClipRect(R, &clip);
        // la police F_BIG fait 64 px : on la reduit pour les petites icones
        TextEntry *e = text_get(F_BIG, letter, C_TEXT, 0);
        if (e) {
            float k = size / 140.0f;
            SDL_Rect d = {x + size / 2 - (int)(e->w * k) / 2, y + size / 2 - (int)(fh * k) / 2, (int)(e->w * k), (int)(e->h * k)};
            SDL_SetTextureAlphaMod(e->tex, 255);
            SDL_RenderCopy(R, e->tex, NULL, &d);
        }
        SDL_RenderSetClipRect(R, NULL);
    }
    mask_corners(x, y, size, size, r, bg);
}

static void fmt_size(char *out, size_t n, double bytes) {
    if (bytes >= 1024.0 * 1024.0) snprintf(out, n, "%.1f Mo", bytes / (1024.0 * 1024.0));
    else                          snprintf(out, n, "%.0f Ko", bytes / 1024.0);
}

static float lerp(float a, float b, float t) { return a + (b - a) * t; }

// ---------------------------------------------------------------- morceaux d'ecran

static void draw_background(void) {
    gradient(0, 0, UI_W, UI_H, C_BG_TOP, C_BG_BOT, true);
    glow(160, -40, 520, RGBA(124, 92, 255, 70));
    glow(1180, 760, 520, RGBA(0, 194, 255, 40));
}

static void draw_spinner(int cx, int cy) {
    float t = SDL_GetTicks() / 90.0f;
    for (int i = 0; i < 10; i++) {
        float ang = i * (float)M_PI * 2 / 10;
        float phase = fmodf(t - i + 100.0f, 10.0f) / 10.0f;
        int a = (int)(60 + 195 * (1.0f - phase));
        int x = cx + (int)(cosf(ang) * 24), y = cy + (int)(sinf(ang) * 24);
        fill_rrect(x - 4, y - 4, 8, 8, 4, with_alpha(C_ACCENT_L, a));
    }
}

static void draw_logo(int x, int y, int size) {
    if (t_logo) {
        SDL_Rect d = {x, y, size, size};
        SDL_RenderCopy(R, t_logo, NULL, &d);
    } else {
        gradient(x, y, size, size, C_ACCENT, C_ACCENT2, false);
    }
}

static void draw_header(UiState *s) {
    draw_logo(40, 30, 52);
    text(F_TITLE, "NolekStore", 108, 28, C_TEXT, AL_LEFT, 0);
    text(F_SMALL, "Tes homebrews Switch, en un clic", 109, 66, C_MUTED, AL_LEFT, 0);

    static const char *labels[TAB_COUNT] = {"Toutes", "Installées", "Mises à jour"};
    int x = 1240, y = 36, h = 44;
    for (int t = TAB_COUNT - 1; t >= 0; t--) {
        char badge[16] = "";
        if (s->tab_counts[t] > 0) snprintf(badge, sizeof(badge), "%d", s->tab_counts[t]);
        int tw = text_w(F_BODYB, labels[t]);
        int bw = badge[0] ? text_w(F_SMALLB, badge) + 16 : 0;
        int w = tw + 40 + (bw ? bw + 10 : 0);
        x -= w;
        bool sel = s->tab == (Tab)t;
        if (sel) {
            glow(x + w / 2, y + h / 2, w / 2 + 30, RGBA(124, 92, 255, 60));
            fill_rrect(x, y, w, h, h / 2, C_ACCENT);
        } else {
            fill_rrect(x, y, w, h, h / 2, RGBA(255, 255, 255, 14));
        }
        int ty = y + (h - TTF_FontHeight(g_font[F_BODYB])) / 2;
        text(F_BODYB, labels[t], x + 20, ty, sel ? C_TEXT : C_TEXT2, AL_LEFT, 0);
        if (bw) {
            int bx = x + 20 + tw + 10, bh = 24;
            Col bc = t == TAB_UPDATES ? C_WARN : sel ? RGBA(255, 255, 255, 60) : C_CHIP;
            fill_rrect(bx, y + (h - bh) / 2, bw, bh, bh / 2, bc);
            text(F_SMALLB, badge, bx + bw / 2, y + (h - TTF_FontHeight(g_font[F_SMALLB])) / 2,
                 t == TAB_UPDATES ? C_GLYPH_TX : C_TEXT, AL_CENTER, 0);
        }
        hit_tabs[t] = (SDL_Rect){x, y, w, h};
        x -= 12;
    }
}

static void status_badge(Status st, int right, int y) {
    const char *label;
    Col c;
    switch (st) {
        case ST_INSTALLED: label = "Installée"; c = C_OK; break;
        case ST_UPDATE:    label = "Mise à jour"; c = C_WARN; break;
        case ST_PRESENT:   label = "Présente"; c = C_INFO; break;
        default: return;
    }
    int w = text_w(F_SMALLB, label) + 22, h = 26;
    fill_rrect(right - w, y, w, h, h / 2, with_alpha(c, 40));
    text(F_SMALLB, label, right - w / 2, y + (h - TTF_FontHeight(g_font[F_SMALLB])) / 2, c, AL_CENTER, 0);
}

static void card_pos(int i, float scroll, int *x, int *y) {
    *x = GRID_X + (i % UI_COLS) * (CARD_W + GAP);
    *y = GRID_Y + (int)roundf((i / UI_COLS - scroll) * (CARD_H + GAP));
}

static void draw_grid(UiState *s) {
    hit_ncards = 0;
    if (s->nvisible == 0) {
        static const char *msg[TAB_COUNT][2] = {
            {"Le catalogue est vide", "Ajoute des applis dans le dossier apps/ du dépôt GitHub."},
            {"Aucune appli installée", "Choisis une appli dans « Toutes » et appuie sur A."},
            {"Tout est à jour", "Aucune mise à jour disponible pour tes applis."},
        };
        int cx = GRID_X + (UI_COLS * CARD_W + (UI_COLS - 1) * GAP) / 2;
        glow(cx, 294, 140, RGBA(124, 92, 255, 50));
        draw_logo(cx - 44, 250, 88);
        text(F_H, msg[s->tab][0], cx, 364, C_TEXT, AL_CENTER, 0);
        text(F_BODY, msg[s->tab][1], cx, 402, C_MUTED, AL_CENTER, 740);
        return;
    }

    // suivi du defilement et de la selection
    int row = s->sel / UI_COLS;
    if (row < s->scroll_target) s->scroll_target = row;
    if (row > s->scroll_target + VIS_ROWS - 1) s->scroll_target = row - VIS_ROWS + 1;
    s->scroll = lerp(s->scroll, s->scroll_target, 0.25f);
    if (fabsf(s->scroll - s->scroll_target) < 0.002f) s->scroll = s->scroll_target;

    float tx = (s->sel % UI_COLS) * (CARD_W + GAP), ty = row * (CARD_H + GAP);
    if (s->hl_x < 0) { s->hl_x = tx; s->hl_y = ty; }
    s->hl_x = lerp(s->hl_x, tx, 0.35f);
    s->hl_y = lerp(s->hl_y, ty, 0.35f);

    SDL_Rect clip = {0, GRID_Y - 16, PANEL_X - 8, VIS_ROWS * (CARD_H + GAP) + 12};
    SDL_RenderSetClipRect(R, &clip);

    // surbrillance glissante
    int hx = GRID_X + (int)s->hl_x, hy = GRID_Y + (int)(s->hl_y - s->scroll * (CARD_H + GAP));
    glow(hx + CARD_W / 2, hy + CARD_H / 2, CARD_W * 3 / 4, RGBA(124, 92, 255, 70));
    fill_rrect(hx - 3, hy - 3, CARD_W + 6, CARD_H + 6, 25, C_ACCENT);

    for (int i = 0; i < s->nvisible; i++) {
        int x, y;
        card_pos(i, s->scroll, &x, &y);
        if (y + CARD_H < clip.y || y > clip.y + clip.h) continue;
        const UiApp *a = &s->apps[s->visible[i]];
        bool sel = i == s->sel;
        Col bg = sel ? C_CARD_SEL : C_CARD;
        fill_rrect(x, y, CARD_W, CARD_H, 22, bg);
        app_icon(a, x + (CARD_W - 132) / 2, y + 24, 132, bg);
        text(F_CARD, a->name, x + CARD_W / 2, y + 170, C_TEXT, AL_CENTER, CARD_W - 28);
        char meta[64], sz[24];
        fmt_size(sz, sizeof(sz), a->size);
        snprintf(meta, sizeof(meta), "v%s  ·  %s", a->version, sz);
        text(F_SMALL, meta, x + CARD_W / 2, y + 204, C_MUTED, AL_CENTER, CARD_W - 28);
        status_badge(a->status, x + CARD_W - 12, y + 12);
        if (hit_ncards < 64) {
            hit_cards[hit_ncards] = (SDL_Rect){x, y, CARD_W, CARD_H};
            hit_card_idx[hit_ncards++] = i;
        }
    }
    SDL_RenderSetClipRect(R, NULL);

    // barre de defilement
    int rows = (s->nvisible + UI_COLS - 1) / UI_COLS;
    if (rows > VIS_ROWS) {
        int track_h = VIS_ROWS * (CARD_H + GAP) - GAP;
        int bar_h = track_h * VIS_ROWS / rows;
        int bar_y = GRID_Y + (int)((track_h - bar_h) * (s->scroll / (rows - VIS_ROWS)));
        fill_rrect(PANEL_X - 18, GRID_Y, 4, track_h, 2, RGBA(255, 255, 255, 14));
        fill_rrect(PANEL_X - 18, bar_y, 4, bar_h, 2, C_ACCENT_L);
    }
}

static void draw_panel(UiState *s) {
    int x = PANEL_X, y = PANEL_Y;
    fill_rrect(x, y, PANEL_W, PANEL_H, 24, C_PANEL);
    hit_action = (SDL_Rect){0, 0, 0, 0};
    if (s->nvisible == 0) {
        draw_logo(x + PANEL_W / 2 - 48, y + 170, 96);
        text(F_BODY, "Sélectionne une appli", x + PANEL_W / 2, y + 286, C_MUTED, AL_CENTER, 0);
        return;
    }
    const UiApp *a = &s->apps[s->visible[s->sel]];

    app_icon(a, x + 24, y + 24, 112, C_PANEL);
    text(F_H, a->name, x + 152, y + 30, C_TEXT, AL_LEFT, PANEL_W - 176);
    char by[96];
    snprintf(by, sizeof(by), "par %s", a->author);
    text(F_SMALL, by, x + 152, y + 68, C_MUTED, AL_LEFT, PANEL_W - 176);
    int cw = text_w(F_SMALLB, a->category) + 24;
    if (cw > PANEL_W - 176) cw = PANEL_W - 176;
    fill_rrect(x + 152, y + 98, cw, 28, 14, C_CHIP);
    text(F_SMALLB, a->category, x + 164, y + 98 + (28 - TTF_FontHeight(g_font[F_SMALLB])) / 2, C_ACCENT_L, AL_LEFT, cw - 24);

    char sz[24];
    fmt_size(sz, sizeof(sz), a->size);
    const char *labels[3] = {"Version", "Taille", "Installée"};
    const char *values[3] = {a->version, sz, a->installed_version ? a->installed_version : (a->status == ST_PRESENT ? "?" : "Non")};
    for (int i = 0; i < 3; i++) {
        int cx = x + 24 + i * 120;
        text(F_SMALL, labels[i], cx, y + 160, C_MUTED, AL_LEFT, 0);
        text(F_BODYB, values[i], cx, y + 184, C_TEXT, AL_LEFT, 112);
    }
    fill_rect(x + 24, y + 228, PANEL_W - 48, 1, C_LINE);

    if (a->description && *a->description)
        text_wrapped(F_BODY, a->description, x + 24, y + 248, C_TEXT2, PANEL_W - 48, 180);
    else
        text(F_BODY, "Aucune description.", x + 24, y + 248, C_MUTED, AL_LEFT, 0);

    // bouton principal
    int bx = x + 24, by2 = y + PANEL_H - 84, bw = PANEL_W - 48, bh = 60;
    const char *label = a->status == ST_UPDATE ? "Mettre à jour" : a->status == ST_INSTALLED ? "Réinstaller" : "Installer";
    if (a->status == ST_INSTALLED) {
        fill_rrect(bx, by2, bw, bh, 18, C_CHIP);
    } else {
        Col c1 = a->status == ST_UPDATE ? C_WARN : C_ACCENT, c2 = a->status == ST_UPDATE ? RGB(255, 112, 67) : C_ACCENT2;
        glow(bx + bw / 2, by2 + bh / 2 + 10, bw / 2 + 20, with_alpha(c1, 50));
        fill_rect(bx, by2, bw, bh, C_PANEL);
        gradient(bx, by2, bw, bh, c1, c2, false);
        mask_corners(bx, by2, bw, bh, 18, C_PANEL);
    }
    int lw = text_w(F_BODYB, label), gw = 26, total = gw + 12 + lw;
    int lx = bx + (bw - total) / 2, cy = by2 + bh / 2;
    glyph(lx, cy, "A");
    text(F_BODYB, label, lx + gw + 12, cy - TTF_FontHeight(g_font[F_BODYB]) / 2, C_TEXT, AL_LEFT, 0);
    hit_action = (SDL_Rect){bx, by2, bw, bh};
}

static void hints(int right, int cy, const char **keys, const char **labels, int n) {
    int x = right;
    for (int i = n - 1; i >= 0; i--) {
        x -= text_w(F_SMALL, labels[i]);
        text(F_SMALL, labels[i], x, cy - TTF_FontHeight(g_font[F_SMALL]) / 2, C_TEXT2, AL_LEFT, 0);
        x -= 8;
        // plusieurs touches separees par des espaces : "L R"
        char tmp[16];
        snprintf(tmp, sizeof(tmp), "%s", keys[i]);
        char *parts[4];
        int np = 0;
        for (char *tok = strtok(tmp, " "); tok && np < 4; tok = strtok(NULL, " ")) parts[np++] = tok;
        for (int k = np - 1; k >= 0; k--) {
            int w = strlen(parts[k]) > 1 || parts[k][0] == 'L' || parts[k][0] == 'R' ? 34 : 26;
            x -= w;
            glyph(x, cy, parts[k]);
            x -= 4;
        }
        x -= 22;
    }
}

static void draw_footer(UiState *s) {
    fill_rect(40, FOOTER_Y, UI_W - 80, 1, C_LINE);
    char left[96];
    snprintf(left, sizeof(left), "github.com/Nolek0/NolekStore  ·  %d appli%s", s->count, s->count > 1 ? "s" : "");
    text(F_SMALL, left, 40, 680, C_MUTED, AL_LEFT, 0);
    const char *keys[] = {"A", "X", "Y", "L R", "+"};
    const char *labels[] = {"Installer", "Désinstaller", "Actualiser", "Onglets", "Quitter"};
    hints(1240, 690, keys, labels, 5);
}

static void draw_toast(UiState *s) {
    if (!s->toast[0]) return;
    Uint32 age = SDL_GetTicks() - s->toast_time;
    if (age > 3600) { s->toast[0] = 0; return; }
    float a = age < 180 ? age / 180.0f : age > 3200 ? 1.0f - (age - 3200) / 400.0f : 1.0f;
    int off = (int)((1.0f - (age < 180 ? age / 180.0f : 1.0f)) * 16);
    Col dot = s->toast_kind == TOAST_OK ? C_OK : s->toast_kind == TOAST_ERR ? C_DANGER : C_INFO;
    char buf[200];
    const char *msg = ellipsize(F_BODY, s->toast, 900, buf, sizeof(buf));
    int w = text_w(F_BODY, msg) + 64, h = 52;
    int x = (UI_W - w) / 2, y = FOOTER_Y - h - 18 + off;
    fill_rrect(x, y, w, h, h / 2, with_alpha(RGB(40, 46, 64), (int)(245 * a)));
    fill_rrect(x + 22, y + h / 2 - 5, 10, 10, 5, with_alpha(dot, (int)(255 * a)));
    text(F_BODY, msg, x + 44, y + (h - TTF_FontHeight(g_font[F_BODY])) / 2, with_alpha(C_TEXT, (int)(255 * a)), AL_LEFT, 0);
}

static void modal_button(SDL_Rect *out, int x, int y, int w, const char *key, const char *label, Col bg, Col boxbg) {
    int h = 54;
    fill_rect(x, y, w, h, boxbg);
    fill_rrect(x, y, w, h, 16, bg);
    int lw = text_w(F_BODYB, label), total = 26 + 10 + lw;
    int lx = x + (w - total) / 2;
    glyph(lx, y + h / 2, key);
    text(F_BODYB, label, lx + 36, y + (h - TTF_FontHeight(g_font[F_BODYB])) / 2, C_TEXT, AL_LEFT, 0);
    *out = (SDL_Rect){x, y, w, h};
}

static void draw_modal(UiState *s) {
    hit_ok = hit_cancel = (SDL_Rect){0, 0, 0, 0};
    if (s->modal == MODAL_NONE) return;
    fill_rect(0, 0, UI_W, UI_H, RGBA(4, 5, 10, 175));
    const UiApp *a = s->modal_app >= 0 && s->modal_app < s->count ? &s->apps[s->modal_app] : NULL;
    const Col box = RGB(27, 32, 45);
    int w = 640, h = 270, x = (UI_W - w) / 2, y = (UI_H - h) / 2;
    glow(UI_W / 2, UI_H / 2, 420, RGBA(124, 92, 255, 45));
    fill_rrect(x, y, w, h, 28, box);

    if (s->modal == MODAL_PROGRESS) {
        app_icon(a, x + 32, y + 32, 88, box);
        text(F_SMALL, "Installation en cours", x + 140, y + 40, C_MUTED, AL_LEFT, 0);
        text(F_H, a ? a->name : "", x + 140, y + 64, C_TEXT, AL_LEFT, 330);
        double pct = s->dl_total > 0 ? s->dl_done / s->dl_total : 0;
        if (pct > 1) pct = 1;
        char p[16];
        snprintf(p, sizeof(p), "%d%%", (int)(pct * 100));
        text(F_TITLE, p, x + w - 32, y + 52, C_TEXT, AL_RIGHT, 0);

        int bx = x + 32, by = y + 160, bw = w - 64, bh = 14;
        fill_rrect(bx, by, bw, bh, 7, RGB(42, 48, 66));
        int fw = (int)(bw * pct);
        if (fw > 0) {
            if (fw < bh) fw = bh;
            gradient(bx, by, fw, bh, C_ACCENT, C_ACCENT2, false);
            mask_corners(bx, by, fw, bh, 7, RGB(42, 48, 66));
            if (fw >= bw - 7) mask_corners(bx, by, fw, bh, 7, box);
            else { tint(t_corner, box); SDL_Rect sl = {0, 0, 64, 64}, dl = {bx, by, 7, 7}; SDL_RenderCopy(R, t_corner, &sl, &dl);
                   SDL_Rect sb = {0, 64, 64, 64}, db = {bx, by + bh - 7, 7, 7}; SDL_RenderCopy(R, t_corner, &sb, &db); }
        }
        char a1[24], a2[24], line[64];
        fmt_size(a1, sizeof(a1), s->dl_done);
        fmt_size(a2, sizeof(a2), s->dl_total);
        snprintf(line, sizeof(line), "%s sur %s", a1, a2);
        text(F_SMALL, line, bx, by + 32, C_MUTED, AL_LEFT, 0);
        const char *k[] = {"B"}, *l[] = {"Annuler"};
        hints(x + w - 32, by + 42, k, l, 1);
        return;
    }

    const char *title, *body, *ok, *cancel;
    Col okc;
    char tbuf[160];
    if (s->modal == MODAL_CONFIRM) {
        snprintf(tbuf, sizeof(tbuf), "Désinstaller %s ?", a ? a->name : "");
        title = tbuf;
        body = "Ses fichiers seront supprimés de la carte SD.";
        ok = "Désinstaller";
        cancel = "Annuler";
        okc = C_DANGER;
    } else {
        title = "NolekStore est à jour";
        body = "Redémarre l'appli pour utiliser la nouvelle version.";
        ok = "Redémarrer";
        cancel = "Plus tard";
        okc = C_ACCENT;
    }
    app_icon(a, x + 32, y + 36, 80, box);
    text(F_H, title, x + 132, y + 44, C_TEXT, AL_LEFT, w - 164);
    text(F_BODY, body, x + 132, y + 86, C_MUTED, AL_LEFT, w - 164);
    int bw = 220, by = y + h - 54 - 32;
    modal_button(&hit_ok, x + w - 32 - bw, by, bw, "A", ok, okc, box);
    modal_button(&hit_cancel, x + w - 32 - bw * 2 - 16, by, bw, "B", cancel, C_CHIP, box);
}

static void draw_center_screen(UiState *s) {
    int cx = UI_W / 2;
    glow(cx, 250, 220, RGBA(124, 92, 255, 80));
    draw_logo(cx - 64, 170, 128);
    text(F_TITLE, "NolekStore", cx, 322, C_TEXT, AL_CENTER, 0);
    if (s->screen == SCREEN_LOADING) {
        draw_spinner(cx, 430);
        text(F_BODY, "Chargement du catalogue...", cx, 480, C_MUTED, AL_CENTER, 0);
    } else {
        text(F_H, "Connexion impossible", cx, 400, C_DANGER, AL_CENTER, 0);
        text(F_BODY, s->error ? s->error : "", cx, 444, C_MUTED, AL_CENTER, 900);
        const char *k[] = {"Y", "+"}, *l[] = {"Réessayer", "Quitter"};
        int w = 26 + 8 + text_w(F_SMALL, l[0]) + 22 + 26 + 8 + text_w(F_SMALL, l[1]);
        hints(cx + w / 2, 520, k, l, 2);
    }
}

// ---------------------------------------------------------------- API

bool ui_init(SDL_Renderer *r, const void *font, size_t font_size, const char *logo_path) {
    R = r;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < F_COUNT; i++) {
        g_font[i] = TTF_OpenFontRW(SDL_RWFromConstMem(font, (int)font_size), 1, FONT_PX[i]);
        if (!g_font[i]) return false;
        if (FONT_BOLD[i]) TTF_SetFontStyle(g_font[i], TTF_STYLE_BOLD);
    }
    t_circle = make_tex(128, 0);
    t_corner = make_tex(128, 1);
    t_glow = make_tex(256, 2);
    SDL_Surface *ls = logo_path ? IMG_Load(logo_path) : NULL;
    if (ls) {
        t_logo = SDL_CreateTextureFromSurface(R, ls);
        SDL_FreeSurface(ls);
    }
    return true;
}

SDL_Renderer *ui_renderer(void) { return R; }

void ui_toast(UiState *s, ToastKind kind, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->toast, sizeof(s->toast), fmt, ap);
    va_end(ap);
    s->toast_kind = kind;
    s->toast_time = SDL_GetTicks();
}

void ui_render(UiState *s) {
    g_frame++;
    SDL_SetRenderDrawColor(R, 0, 0, 0, 255);
    SDL_RenderClear(R);
    draw_background();
    if (s->screen == SCREEN_LIST) {
        draw_header(s);
        draw_grid(s);
        draw_panel(s);
        draw_footer(s);
        draw_toast(s);
    } else {
        draw_center_screen(s);
    }
    draw_modal(s);
    SDL_RenderPresent(R);
}

static bool in(SDL_Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

int ui_hit(UiState *s, int x, int y) {
    if (s->modal != MODAL_NONE) {
        if (in(hit_ok, x, y)) return HIT_MODAL_OK;
        if (in(hit_cancel, x, y)) return HIT_MODAL_CANCEL;
        return HIT_NONE;
    }
    for (int t = 0; t < TAB_COUNT; t++) if (in(hit_tabs[t], x, y)) return HIT_TAB0 - t;
    if (in(hit_action, x, y)) return HIT_ACTION;
    SDL_Rect grid = {0, GRID_Y - 16, PANEL_X - 8, VIS_ROWS * (CARD_H + GAP) + 12};
    if (!in(grid, x, y)) return HIT_NONE;
    for (int i = 0; i < hit_ncards; i++) if (in(hit_cards[i], x, y)) return hit_card_idx[i];
    return HIT_NONE;
}

void ui_shutdown(void) {
    for (int i = 0; i < CACHE_N; i++) {
        if (g_cache[i].str) { free(g_cache[i].str); SDL_DestroyTexture(g_cache[i].tex); }
        g_cache[i].str = NULL;
    }
    SDL_DestroyTexture(t_circle);
    SDL_DestroyTexture(t_corner);
    SDL_DestroyTexture(t_glow);
    if (t_logo) SDL_DestroyTexture(t_logo);
    for (int i = 0; i < F_COUNT; i++) if (g_font[i]) TTF_CloseFont(g_font[i]);
}

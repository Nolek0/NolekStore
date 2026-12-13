// Interface graphique de NolekStore (SDL2, 1280x720).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <SDL2/SDL.h>

#define UI_W 1280
#define UI_H 720
#define UI_COLS 3

typedef enum { ST_NONE, ST_PRESENT, ST_INSTALLED, ST_UPDATE } Status;
typedef enum { SCREEN_LOADING, SCREEN_LIST, SCREEN_ERROR } Screen;
typedef enum { MODAL_NONE, MODAL_PROGRESS, MODAL_CONFIRM, MODAL_RESTART } Modal;
typedef enum { TOAST_INFO, TOAST_OK, TOAST_ERR } ToastKind;
typedef enum { TAB_ALL, TAB_INSTALLED, TAB_UPDATES, TAB_COUNT } Tab;

typedef struct {
    const char *id, *name, *author, *version, *category, *description;
    const char *installed_version;  // NULL si non installee
    double size;
    Status status;
    SDL_Texture *icon;              // NULL : icone generee
} UiApp;

typedef struct {
    Screen screen;
    const char *error;

    UiApp *apps;
    int count;
    int visible[512];               // indices dans apps[] pour l'onglet courant
    int nvisible;
    int sel;                        // position dans visible[]
    Tab tab;
    int tab_counts[TAB_COUNT];

    float scroll, scroll_target;    // en lignes de cartes
    float hl_x, hl_y;               // position animee de la selection

    char toast[200];
    ToastKind toast_kind;
    Uint32 toast_time;

    Modal modal;
    int modal_app;                  // index dans apps[]
    double dl_done, dl_total;
} UiState;

// Zones tactiles renvoyees par ui_hit().
enum { HIT_NONE = -1, HIT_ACTION = -2, HIT_TAB0 = -10, HIT_MODAL_OK = -20, HIT_MODAL_CANCEL = -21 };

bool ui_init(SDL_Renderer *r, const void *font, size_t font_size, const char *logo_path);
void ui_render(UiState *s);
int  ui_hit(UiState *s, int x, int y);  // >= 0 : position de carte dans visible[]
void ui_toast(UiState *s, ToastKind kind, const char *fmt, ...);
void ui_shutdown(void);
SDL_Renderer *ui_renderer(void);

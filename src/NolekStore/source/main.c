// NolekStore - installe sur la Switch les homebrews publies sur GitHub
// (depot Nolek0/NolekStore, fichier catalog.json). Interface : ui.c
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>
#include <curl/curl.h>
#include <jansson.h>
#include "ui.h"

#ifndef APP_VERSION
#define APP_VERSION "2.0.0"
#endif
#define SELF_ID     "NolekStore"
#define SELF_PATH   "sdmc:/switch/NolekStore/NolekStore.nro"
#define REPO        "Nolek0/NolekStore"
#define CATALOG_API "https://api.github.com/repos/" REPO "/contents/catalog.json?ref=main"
#define CATALOG_RAW "https://raw.githubusercontent.com/" REPO "/main/catalog.json"
#define CFG_DIR     "sdmc:/config/NolekStore"
#define DB_FILE     CFG_DIR "/installed.json"
#define ICON_DIR    CFG_DIR "/icons"
#define USER_AGENT  "NolekStore/" APP_VERSION
#define MAX_APPS    512

static UiState  S;
static UiApp    g_apps[MAX_APPS];
static json_t  *g_catalog = NULL;  // tableau "apps"
static json_t  *g_db = NULL;       // id -> {hash, version, files[]}
static PadState g_pad;

// ---------------------------------------------------------------- utilitaires

static void mkdirs_for(const char *path) {
    char tmp[FS_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 6; *p; p++) {  // saute "sdmc:/"
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
}

static const char *jstr(json_t *obj, const char *key, const char *def) {
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : def;
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

// ---------------------------------------------------------------- base locale

static void db_load(void) {
    json_error_t err;
    g_db = json_load_file(DB_FILE, 0, &err);
    if (!json_is_object(g_db)) {
        json_decref(g_db);
        g_db = json_object();
    }
}

static void db_save(void) {
    mkdirs_for(DB_FILE);
    json_dump_file(g_db, DB_FILE, JSON_INDENT(2));
}

// ---------------------------------------------------------------- reseau

typedef struct { char *data; size_t len; } MemBuf;

static size_t mem_write(void *ptr, size_t size, size_t nmemb, void *ud) {
    MemBuf *b = ud;
    size_t n = size * nmemb;
    char *p = realloc(b->data, b->len + n + 1);
    if (!p) return 0;
    b->data = p;
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

static CURL *curl_new(const char *url) {
    CURL *c = curl_easy_init();
    if (!c) return NULL;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    return c;
}

static bool fetch_mem(const char *url, bool github_raw, MemBuf *out) {
    out->data = NULL;
    out->len = 0;
    CURL *c = curl_new(url);
    if (!c) return false;
    struct curl_slist *hdr = NULL;
    if (github_raw) {
        hdr = curl_slist_append(hdr, "Accept: application/vnd.github.raw");
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
    }
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    CURLcode rc = curl_easy_perform(c);
    curl_slist_free_all(hdr);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) {
        free(out->data);
        out->data = NULL;
        return false;
    }
    return true;
}

static size_t fwrite_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    return fwrite(ptr, size, nmemb, (FILE *)ud);
}

// ---------------------------------------------------------------- catalogue (thread)

static SDL_Thread *g_cat_thread = NULL;
static SDL_atomic_t g_cat_state;   // 0 rien, 1 en cours, 2 pret, 3 erreur
static json_t *g_cat_result = NULL;

static int catalog_thread(void *ud) {
    (void)ud;
    MemBuf buf;
    // L'API GitHub n'a pas de cache ; raw.githubusercontent.com sert de secours.
    if (!fetch_mem(CATALOG_API, true, &buf) && !fetch_mem(CATALOG_RAW, false, &buf)) {
        SDL_AtomicSet(&g_cat_state, 3);
        return 0;
    }
    json_error_t err;
    json_t *root = json_loads(buf.data, 0, &err);
    free(buf.data);
    if (!json_is_array(json_object_get(root, "apps"))) {
        json_decref(root);
        SDL_AtomicSet(&g_cat_state, 3);
        return 0;
    }
    g_cat_result = root;
    SDL_AtomicSet(&g_cat_state, 2);
    return 0;
}

// ---------------------------------------------------------------- icones (thread)

typedef struct {
    char url[512];
    char path[128];
    SDL_atomic_t ready;  // 1 : fichier disponible sur la SD
    bool loaded;
} IconJob;

static IconJob g_icons[MAX_APPS];
static int g_nicons = 0;
static SDL_Thread *g_icon_thread = NULL;
static SDL_atomic_t g_icon_cancel;

static int icon_thread(void *ud) {
    (void)ud;
    mkdir(CFG_DIR, 0777);
    mkdir(ICON_DIR, 0777);
    for (int i = 0; i < g_nicons && !SDL_AtomicGet(&g_icon_cancel); i++) {
        IconJob *j = &g_icons[i];
        if (!j->url[0]) continue;
        if (!file_exists(j->path)) {
            char part[160];
            snprintf(part, sizeof(part), "%s.part", j->path);
            FILE *f = fopen(part, "wb");
            if (!f) continue;
            CURL *c = curl_new(j->url);
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, fwrite_cb);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
            CURLcode rc = curl_easy_perform(c);
            curl_easy_cleanup(c);
            fclose(f);
            if (rc != CURLE_OK || rename(part, j->path) != 0) {
                unlink(part);
                continue;
            }
        }
        SDL_AtomicSet(&j->ready, 1);
    }
    return 0;
}

static void icons_stop(void) {
    if (!g_icon_thread) return;
    SDL_AtomicSet(&g_icon_cancel, 1);
    SDL_WaitThread(g_icon_thread, NULL);
    g_icon_thread = NULL;
}

static void icons_start(void) {
    icons_stop();
    g_nicons = (int)json_array_size(g_catalog);
    for (int i = 0; i < g_nicons; i++) {
        json_t *icon = json_object_get(json_array_get(g_catalog, i), "icon");
        const char *url = jstr(icon, "url", ""), *sha = jstr(icon, "sha256", "");
        snprintf(g_icons[i].url, sizeof(g_icons[i].url), "%s", url);
        snprintf(g_icons[i].path, sizeof(g_icons[i].path), ICON_DIR "/%.16s.img", sha[0] ? sha : "none");
        if (!sha[0]) g_icons[i].url[0] = 0;
        SDL_AtomicSet(&g_icons[i].ready, 0);
        g_icons[i].loaded = false;
    }
    SDL_AtomicSet(&g_icon_cancel, 0);
    g_icon_thread = SDL_CreateThread(icon_thread, "icons", NULL);
}

static void icons_poll(void) {
    for (int i = 0; i < g_nicons && i < S.count; i++) {
        IconJob *j = &g_icons[i];
        if (j->loaded || !SDL_AtomicGet(&j->ready)) continue;
        j->loaded = true;
        SDL_Surface *s = IMG_Load(j->path);
        if (!s) {
            unlink(j->path);  // fichier abime : sera retelecharge au prochain lancement
            continue;
        }
        g_apps[i].icon = SDL_CreateTextureFromSurface(ui_renderer(), s);
        SDL_FreeSurface(s);
    }
}

// ---------------------------------------------------------------- etat des applis

static Status compute_status(json_t *app, const char **installed_version) {
    const char *id = jstr(app, "id", "");
    json_t *rec = json_object_get(g_db, id);
    *installed_version = NULL;
    if (rec) {
        *installed_version = jstr(rec, "version", "?");
        return strcmp(jstr(rec, "hash", ""), jstr(app, "hash", "")) == 0 ? ST_INSTALLED : ST_UPDATE;
    }
    json_t *files = json_object_get(app, "files");
    if (json_array_size(files) > 0) {
        char p[FS_MAX_PATH];
        snprintf(p, sizeof(p), "sdmc:%s", jstr(json_array_get(files, 0), "path", ""));
        if (file_exists(p)) return ST_PRESENT;
    }
    return ST_NONE;
}

static bool in_tab(const UiApp *a, Tab t) {
    if (t == TAB_INSTALLED) return a->status != ST_NONE;
    if (t == TAB_UPDATES) return a->status == ST_UPDATE;
    return true;
}

// Recalcule les etats, les compteurs d'onglets et la liste visible,
// en gardant la selection sur la meme appli si possible.
static void refresh_view(void) {
    const char *keep = S.nvisible > 0 ? g_apps[S.visible[S.sel]].id : NULL;
    for (int i = 0; i < S.count; i++)
        g_apps[i].status = compute_status(json_array_get(g_catalog, i), &g_apps[i].installed_version);

    for (int t = 0; t < TAB_COUNT; t++) S.tab_counts[t] = 0;
    for (int i = 0; i < S.count; i++) {
        if (in_tab(&g_apps[i], TAB_INSTALLED)) S.tab_counts[TAB_INSTALLED]++;
        if (in_tab(&g_apps[i], TAB_UPDATES)) S.tab_counts[TAB_UPDATES]++;
    }
    S.tab_counts[TAB_ALL] = 0;  // pas de badge sur "Toutes"

    S.nvisible = 0;
    int new_sel = -1;
    for (int i = 0; i < S.count; i++) {
        if (!in_tab(&g_apps[i], S.tab)) continue;
        if (keep && new_sel < 0 && strcmp(g_apps[i].id, keep) == 0) new_sel = S.nvisible;
        S.visible[S.nvisible++] = i;
    }
    if (new_sel >= 0) S.sel = new_sel;
    if (S.sel >= S.nvisible) S.sel = S.nvisible ? S.nvisible - 1 : 0;
}

static void set_tab(Tab t) {
    if (S.tab == t) return;
    S.tab = t;
    S.sel = 0;
    S.scroll = S.scroll_target = 0;
    S.hl_x = -1;
    const char *keep = NULL;
    (void)keep;
    S.nvisible = 0;  // pas de selection a conserver entre onglets
    refresh_view();
}

static void apply_catalog(json_t *root) {
    icons_stop();
    for (int i = 0; i < S.count; i++)
        if (g_apps[i].icon) SDL_DestroyTexture(g_apps[i].icon);
    memset(g_apps, 0, sizeof(g_apps));

    json_decref(g_catalog);
    g_catalog = json_incref(json_object_get(root, "apps"));
    json_decref(root);

    const char *keep = S.nvisible > 0 ? NULL : NULL;
    (void)keep;
    S.apps = g_apps;
    S.count = (int)json_array_size(g_catalog);
    if (S.count > MAX_APPS) S.count = MAX_APPS;
    for (int i = 0; i < S.count; i++) {
        json_t *a = json_array_get(g_catalog, i);
        UiApp *u = &g_apps[i];
        u->id = jstr(a, "id", "?");
        u->name = jstr(a, "name", u->id);
        u->author = jstr(a, "author", "?");
        u->version = jstr(a, "version", "?");
        u->category = jstr(a, "category", "Homebrew");
        u->description = jstr(a, "description", "");
        u->size = json_number_value(json_object_get(a, "size"));
    }
    S.nvisible = 0;
    refresh_view();
    S.screen = SCREEN_LIST;
    icons_start();
}

static void start_catalog_load(bool silent) {
    if (SDL_AtomicGet(&g_cat_state) == 1) return;
    if (g_cat_thread) SDL_WaitThread(g_cat_thread, NULL);
    SDL_AtomicSet(&g_cat_state, 1);
    if (!silent || S.count == 0) S.screen = SCREEN_LOADING;
    else ui_toast(&S, TOAST_INFO, "Actualisation du catalogue...");
    g_cat_thread = SDL_CreateThread(catalog_thread, "catalog", NULL);
}

static void poll_catalog(void) {
    int st = SDL_AtomicGet(&g_cat_state);
    if (st == 2) {
        SDL_AtomicSet(&g_cat_state, 0);
        bool first = S.count == 0;
        apply_catalog(g_cat_result);
        g_cat_result = NULL;
        if (!first) ui_toast(&S, TOAST_OK, "Catalogue à jour : %d appli%s", S.count, S.count > 1 ? "s" : "");
        else if (S.tab_counts[TAB_UPDATES] > 0)
            ui_toast(&S, TOAST_INFO, "%d mise%s à jour disponible%s", S.tab_counts[TAB_UPDATES],
                     S.tab_counts[TAB_UPDATES] > 1 ? "s" : "", S.tab_counts[TAB_UPDATES] > 1 ? "s" : "");
    } else if (st == 3) {
        SDL_AtomicSet(&g_cat_state, 0);
        if (S.count == 0) {
            S.screen = SCREEN_ERROR;
            S.error = "Impossible de joindre GitHub. Vérifie que la Switch est connectée à Internet.";
        } else {
            ui_toast(&S, TOAST_ERR, "Impossible de joindre GitHub");
        }
    }
}

// ---------------------------------------------------------------- installation

typedef struct {
    FILE *f;
    Sha256Context sha;
    double done_before;
    Uint32 last_draw;
    bool cancelled;
} DlCtx;

static size_t file_write(void *ptr, size_t size, size_t nmemb, void *ud) {
    DlCtx *d = ud;
    size_t n = size * nmemb;
    sha256ContextUpdate(&d->sha, ptr, n);
    return fwrite(ptr, 1, n, d->f);
}

static int progress_cb(void *ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    (void)dltotal; (void)ultotal; (void)ulnow;
    DlCtx *d = ud;
    SDL_PumpEvents();
    padUpdate(&g_pad);
    if (padGetButtonsDown(&g_pad) & HidNpadButton_B) {
        d->cancelled = true;
        return 1;
    }
    Uint32 now = SDL_GetTicks();
    if (now - d->last_draw >= 16) {
        d->last_draw = now;
        S.dl_done = d->done_before + (double)dlnow;
        icons_poll();
        ui_render(&S);
    }
    return 0;
}

static bool download_file(json_t *file, DlCtx *d, char *err, size_t errlen) {
    const char *url = jstr(file, "url", NULL);
    const char *path = jstr(file, "path", NULL);
    const char *want = jstr(file, "sha256", "");
    if (!url || !path || path[0] != '/' || strstr(path, "..")) {
        snprintf(err, errlen, "catalogue invalide");
        return false;
    }

    char dest[FS_MAX_PATH], part[FS_MAX_PATH + 8];
    snprintf(dest, sizeof(dest), "sdmc:%s", path);
    snprintf(part, sizeof(part), "%s.part", dest);
    mkdirs_for(dest);

    d->f = fopen(part, "wb");
    if (!d->f) {
        snprintf(err, errlen, "écriture impossible sur la carte SD");
        return false;
    }
    sha256ContextCreate(&d->sha);

    CURL *c = curl_new(url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, file_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, d);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, d);
    CURLcode rc = curl_easy_perform(c);
    curl_easy_cleanup(c);
    fclose(d->f);

    if (rc != CURLE_OK) {
        unlink(part);
        if (d->cancelled) snprintf(err, errlen, "annulé");
        else              snprintf(err, errlen, "téléchargement échoué (%s)", curl_easy_strerror(rc));
        return false;
    }

    u8 hash[SHA256_HASH_SIZE];
    char hex[SHA256_HASH_SIZE * 2 + 1];
    sha256ContextGetHash(&d->sha, hash);
    for (int i = 0; i < SHA256_HASH_SIZE; i++) sprintf(hex + i * 2, "%02x", hash[i]);
    if (want[0] && strcmp(hex, want) != 0) {
        unlink(part);
        snprintf(err, errlen, "fichier corrompu, réessaie");
        return false;
    }

    unlink(dest);
    if (rename(part, dest) != 0) {
        unlink(part);
        snprintf(err, errlen, "remplacement impossible");
        return false;
    }
    d->done_before += json_number_value(json_object_get(file, "size"));
    return true;
}

static void install_app(int idx) {
    json_t *app = json_array_get(g_catalog, idx);
    const char *id = jstr(app, "id", "?");
    const char *name = jstr(app, "name", id);
    json_t *files = json_object_get(app, "files");

    S.modal = MODAL_PROGRESS;
    S.modal_app = idx;
    S.dl_done = 0;
    S.dl_total = json_number_value(json_object_get(app, "size"));
    ui_render(&S);

    DlCtx d = {0};
    appletSetAutoSleepDisabled(true);
    char err[160] = "";
    bool ok = true;
    size_t i;
    json_t *f;
    json_array_foreach(files, i, f) {
        if (!download_file(f, &d, err, sizeof(err))) { ok = false; break; }
    }
    appletSetAutoSleepDisabled(false);
    S.modal = MODAL_NONE;

    if (!ok) {
        ui_toast(&S, d.cancelled ? TOAST_INFO : TOAST_ERR, "%s : %s", name, err);
        return;
    }

    json_t *paths = json_array();
    json_array_foreach(files, i, f) json_array_append_new(paths, json_string(jstr(f, "path", "")));
    json_t *rec = json_object();
    json_object_set_new(rec, "hash", json_string(jstr(app, "hash", "")));
    json_object_set_new(rec, "version", json_string(jstr(app, "version", "")));
    json_object_set_new(rec, "files", paths);
    json_object_set_new(g_db, id, rec);
    db_save();
    refresh_view();

    if (strcmp(id, SELF_ID) == 0) {
        S.modal = MODAL_RESTART;
        S.modal_app = idx;
    } else {
        ui_toast(&S, TOAST_OK, "%s %s est installée. Elle est dans le menu Homebrew.", name, jstr(app, "version", ""));
    }
}

static void uninstall_app(int idx) {
    json_t *app = json_array_get(g_catalog, idx);
    const char *id = jstr(app, "id", "?");
    const char *name = jstr(app, "name", id);
    json_t *rec = json_object_get(g_db, id);
    json_t *list = rec ? json_object_get(rec, "files") : NULL;
    size_t i;
    json_t *f;
    int removed = 0;
    char p[FS_MAX_PATH];

    if (list) {
        json_array_foreach(list, i, f) {
            snprintf(p, sizeof(p), "sdmc:%s", json_string_value(f) ? json_string_value(f) : "");
            if (unlink(p) == 0) removed++;
        }
    } else {
        json_array_foreach(json_object_get(app, "files"), i, f) {
            snprintf(p, sizeof(p), "sdmc:%s", jstr(f, "path", ""));
            if (unlink(p) == 0) removed++;
        }
    }
    snprintf(p, sizeof(p), "sdmc:/switch/%s", id);
    rmdir(p);  // seulement si le dossier est vide

    json_object_del(g_db, id);
    db_save();
    refresh_view();
    ui_toast(&S, TOAST_OK, "%s désinstallée (%d fichier%s supprimé%s)", name, removed,
             removed > 1 ? "s" : "", removed > 1 ? "s" : "");
}

// ---------------------------------------------------------------- actions

static int selected_app(void) { return S.nvisible > 0 ? S.visible[S.sel] : -1; }

static void action_install(void) {
    int i = selected_app();
    if (i >= 0) install_app(i);
}

static void action_uninstall(void) {
    int i = selected_app();
    if (i < 0) return;
    if (strcmp(g_apps[i].id, SELF_ID) == 0) {
        ui_toast(&S, TOAST_INFO, "NolekStore ne peut pas se désinstaller lui-même");
    } else if (g_apps[i].status == ST_NONE) {
        ui_toast(&S, TOAST_INFO, "%s n'est pas installée", g_apps[i].name);
    } else {
        S.modal = MODAL_CONFIRM;
        S.modal_app = i;
    }
}

static bool g_quit = false;

static void modal_answer(bool ok) {
    Modal m = S.modal;
    S.modal = MODAL_NONE;
    if (m == MODAL_CONFIRM && ok) {
        uninstall_app(S.modal_app);
    } else if (m == MODAL_RESTART && ok) {
        if (envHasNextLoad()) {
            envSetNextLoad(SELF_PATH, SELF_PATH);
            g_quit = true;
        } else {
            ui_toast(&S, TOAST_INFO, "Relance NolekStore depuis le menu Homebrew");
        }
    }
}

static void move_sel(int delta) {
    if (S.nvisible == 0) return;
    int n = S.sel + delta;
    if (delta == 1 || delta == -1) {
        if (n < 0 || n >= S.nvisible) return;
    } else {
        if (n < 0) n = S.sel % UI_COLS == S.sel ? S.sel : S.sel % UI_COLS;
        if (n >= S.nvisible) {
            // ligne du dessous incomplete : va sur la derniere carte
            if (S.sel / UI_COLS < (S.nvisible - 1) / UI_COLS) n = S.nvisible - 1;
            else return;
        }
    }
    S.sel = n;
}

static void handle_touch(int x, int y) {
    int hit = ui_hit(&S, x, y);
    if (S.modal == MODAL_CONFIRM || S.modal == MODAL_RESTART) {
        if (hit == HIT_MODAL_OK) modal_answer(true);
        else if (hit == HIT_MODAL_CANCEL) modal_answer(false);
        return;
    }
    if (S.screen != SCREEN_LIST || S.modal != MODAL_NONE) return;
    if (hit >= 0) {
        if (hit == S.sel) action_install();
        else S.sel = hit;
    } else if (hit == HIT_ACTION) {
        action_install();
    } else if (hit <= HIT_TAB0 && hit > HIT_TAB0 - TAB_COUNT) {
        set_tab((Tab)(HIT_TAB0 - hit));
    }
}

// ---------------------------------------------------------------- main

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;
    romfsInit();
    socketInitializeDefault();
    plInitialize(PlServiceType_User);

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER);
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG);
    TTF_Init();
    SDL_Window *win = SDL_CreateWindow("NolekStore", 0, 0, UI_W, UI_H, 0);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);

    PlFontData font;
    plGetSharedFontByType(&font, PlSharedFontType_Standard);
    ui_init(ren, font.address, font.size, "romfs:/logo.png");

    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&g_pad);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    db_load();

    S.hl_x = -1;
    S.modal_app = -1;
    start_catalog_load(false);

    const u64 NAV = HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_AnyLeft | HidNpadButton_AnyRight;
    u64 rep_btn = 0;
    Uint32 rep_start = 0, rep_last = 0;

    while (!g_quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) g_quit = true;
            else if (e.type == SDL_FINGERDOWN) handle_touch((int)(e.tfinger.x * UI_W), (int)(e.tfinger.y * UI_H));
        }

        poll_catalog();
        icons_poll();

        padUpdate(&g_pad);
        u64 down = padGetButtonsDown(&g_pad);
        u64 held = padGetButtons(&g_pad);

        // repetition quand on garde une direction enfoncee
        u64 nav = held & NAV;
        Uint32 now = SDL_GetTicks();
        if (down & NAV) {
            rep_btn = down & NAV;
            rep_start = rep_last = now;
        } else if (nav && (nav & rep_btn) && now - rep_start > 380 && now - rep_last > 85) {
            down |= nav & rep_btn;
            rep_last = now;
        } else if (!nav) {
            rep_btn = 0;
        }

        if (down & HidNpadButton_Plus) break;

        if (S.modal == MODAL_CONFIRM || S.modal == MODAL_RESTART) {
            if (down & HidNpadButton_A) modal_answer(true);
            else if (down & HidNpadButton_B) modal_answer(false);
        } else if (S.screen == SCREEN_ERROR) {
            if (down & HidNpadButton_Y) start_catalog_load(false);
        } else if (S.screen == SCREEN_LIST) {
            if (down & HidNpadButton_AnyRight) move_sel(1);
            if (down & HidNpadButton_AnyLeft) move_sel(-1);
            if (down & HidNpadButton_AnyDown) move_sel(UI_COLS);
            if (down & HidNpadButton_AnyUp) move_sel(-UI_COLS);
            if (down & (HidNpadButton_R | HidNpadButton_ZR)) set_tab((Tab)((S.tab + 1) % TAB_COUNT));
            if (down & (HidNpadButton_L | HidNpadButton_ZL)) set_tab((Tab)((S.tab + TAB_COUNT - 1) % TAB_COUNT));
            if (down & HidNpadButton_A) action_install();
            if (down & HidNpadButton_X) action_uninstall();
            if (down & HidNpadButton_Y) start_catalog_load(true);
        }

        ui_render(&S);
    }

    icons_stop();
    if (g_cat_thread) SDL_WaitThread(g_cat_thread, NULL);
    for (int i = 0; i < S.count; i++) if (g_apps[i].icon) SDL_DestroyTexture(g_apps[i].icon);
    ui_shutdown();
    json_decref(g_catalog);
    json_decref(g_db);
    curl_global_cleanup();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    TTF_Quit();
    IMG_Quit();
    SDL_Quit();
    plExit();
    socketExit();
    romfsExit();
    return 0;
}

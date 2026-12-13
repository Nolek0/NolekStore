// NolekStore - installe sur la Switch les homebrews publies sur GitHub
// (depot Nolek0/NolekStore, fichier catalog.json).
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <switch.h>
#include <curl/curl.h>
#include <jansson.h>

#define VERSION     "1.0.0"
#define SELF_ID     "NolekStore"
#define REPO        "Nolek0/NolekStore"
#define CATALOG_API "https://api.github.com/repos/" REPO "/contents/catalog.json?ref=main"
#define CATALOG_RAW "https://raw.githubusercontent.com/" REPO "/main/catalog.json"
#define CFG_DIR     "sdmc:/config/NolekStore"
#define DB_FILE     CFG_DIR "/installed.json"
#define USER_AGENT  "NolekStore/" VERSION

#define LIST_ROWS 18

typedef enum { ST_NONE, ST_PRESENT, ST_INSTALLED, ST_UPDATE } Status;

static json_t *g_catalog = NULL;  // tableau "apps"
static json_t *g_db = NULL;       // id -> {hash, version, files[]}
static size_t  g_count = 0;
static size_t  g_sel = 0, g_top = 0;
static char    g_msg[256] = "";
static PadState g_pad;
static long    g_confirm = -1;  // index en attente de confirmation de desinstallation

// ---------------------------------------------------------------- utilitaires

static void set_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof(g_msg), fmt, ap);
    va_end(ap);
}

static void fmt_size(char *out, size_t n, double bytes) {
    if (bytes >= 1024.0 * 1024.0) snprintf(out, n, "%.1f Mo", bytes / (1024.0 * 1024.0));
    else                          snprintf(out, n, "%.0f Ko", bytes / 1024.0);
}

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

static Status app_status(json_t *app) {
    const char *id = jstr(app, "id", "");
    json_t *rec = json_object_get(g_db, id);
    if (rec) {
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

static void draw(void);

static bool load_catalog(void) {
    consoleClear();
    printf("\x1b[1;1H\x1b[36mNolekStore v" VERSION "\x1b[0m\n\nChargement du catalogue...\n");
    consoleUpdate(NULL);

    MemBuf buf;
    // L'API GitHub n'a pas de cache ; raw.githubusercontent.com sert de secours.
    if (!fetch_mem(CATALOG_API, true, &buf) && !fetch_mem(CATALOG_RAW, false, &buf)) {
        set_msg("\x1b[31mImpossible de joindre GitHub. Verifiez la connexion Internet.\x1b[0m");
        return false;
    }
    json_error_t err;
    json_t *root = json_loads(buf.data, 0, &err);
    free(buf.data);
    json_t *apps = json_object_get(root, "apps");
    if (!json_is_array(apps)) {
        json_decref(root);
        set_msg("\x1b[31mCatalogue invalide.\x1b[0m");
        return false;
    }
    json_decref(g_catalog);
    g_catalog = json_incref(apps);
    json_decref(root);
    g_count = json_array_size(g_catalog);
    if (g_sel >= g_count) g_sel = g_count ? g_count - 1 : 0;
    set_msg("Catalogue a jour : %zu appli(s).", g_count);
    return true;
}

// ---------------------------------------------------------------- telechargement

typedef struct {
    FILE *f;
    Sha256Context sha;
    const char *label;
    double done_before, total;
    u64 last_draw;
    bool cancelled;
} DlCtx;

static size_t file_write(void *ptr, size_t size, size_t nmemb, void *ud) {
    DlCtx *d = ud;
    size_t n = size * nmemb;
    sha256ContextUpdate(&d->sha, ptr, n);
    return fwrite(ptr, 1, n, d->f);
}

static int progress_cb(void *ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    DlCtx *d = ud;
    padUpdate(&g_pad);
    if (padGetButtonsDown(&g_pad) & HidNpadButton_B) {
        d->cancelled = true;
        return 1;
    }
    u64 now = armTicksToNs(armGetSystemTick());
    if (now - d->last_draw < 100000000ULL) return 0;  // 10 rafraichissements/s
    d->last_draw = now;

    double done = d->done_before + (double)dlnow;
    double pct = d->total > 0 ? done * 100.0 / d->total : 0;
    if (pct > 100) pct = 100;
    int bar = (int)(pct / 2.5);  // 40 cases
    char a[32], b[32];
    fmt_size(a, sizeof(a), done);
    fmt_size(b, sizeof(b), d->total);
    printf("\x1b[40;1H\x1b[2K %s\n\x1b[2K [", d->label);
    for (int i = 0; i < 40; i++) printf(i < bar ? "#" : ".");
    printf("] %3.0f%%  %s / %s   (B : annuler)", pct, a, b);
    consoleUpdate(NULL);
    return 0;
}

static bool download_file(json_t *file, DlCtx *d, char *err, size_t errlen) {
    const char *url = jstr(file, "url", NULL);
    const char *path = jstr(file, "path", NULL);
    const char *want = jstr(file, "sha256", "");
    if (!url || !path || path[0] != '/' || strstr(path, "..")) {
        snprintf(err, errlen, "entree de catalogue invalide");
        return false;
    }

    char dest[FS_MAX_PATH], part[FS_MAX_PATH];
    snprintf(dest, sizeof(dest), "sdmc:%s", path);
    snprintf(part, sizeof(part), "%s.part", dest);
    mkdirs_for(dest);

    d->f = fopen(part, "wb");
    if (!d->f) {
        snprintf(err, errlen, "ecriture impossible : %s", path);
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
        if (d->cancelled) snprintf(err, errlen, "annule");
        else              snprintf(err, errlen, "telechargement echoue (%s)", curl_easy_strerror(rc));
        return false;
    }

    u8 hash[SHA256_HASH_SIZE];
    char hex[SHA256_HASH_SIZE * 2 + 1];
    sha256ContextGetHash(&d->sha, hash);
    for (int i = 0; i < SHA256_HASH_SIZE; i++) sprintf(hex + i * 2, "%02x", hash[i]);
    if (want[0] && strcmp(hex, want) != 0) {
        unlink(part);
        snprintf(err, errlen, "fichier corrompu (sha256) : %s", path);
        return false;
    }

    unlink(dest);
    if (rename(part, dest) != 0) {
        unlink(part);
        snprintf(err, errlen, "remplacement impossible : %s", path);
        return false;
    }
    d->done_before += json_number_value(json_object_get(file, "size"));
    return true;
}

static void install_app(json_t *app) {
    const char *id = jstr(app, "id", "?");
    const char *name = jstr(app, "name", id);
    json_t *files = json_object_get(app, "files");

    DlCtx d = {0};
    char label[128];
    snprintf(label, sizeof(label), "Installation de %s...", name);
    d.label = label;
    d.total = json_number_value(json_object_get(app, "size"));

    appletSetAutoSleepDisabled(true);
    char err[160] = "";
    bool ok = true;
    size_t i;
    json_t *f;
    json_array_foreach(files, i, f) {
        if (!download_file(f, &d, err, sizeof(err))) { ok = false; break; }
    }
    appletSetAutoSleepDisabled(false);

    if (!ok) {
        set_msg("\x1b[31m%s : %s\x1b[0m", name, err);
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

    if (strcmp(id, SELF_ID) == 0)
        set_msg("\x1b[32mNolekStore mis a jour. Relancez-le pour utiliser la nouvelle version.\x1b[0m");
    else
        set_msg("\x1b[32m%s v%s installe. Il est dans le menu Homebrew.\x1b[0m", name, jstr(app, "version", "?"));
}

static void uninstall_app(json_t *app) {
    const char *id = jstr(app, "id", "?");
    const char *name = jstr(app, "name", id);
    if (strcmp(id, SELF_ID) == 0) {
        set_msg("NolekStore ne peut pas se desinstaller lui-meme.");
        return;
    }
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
    rmdir(p);  // ne supprime que si le dossier est vide

    json_object_del(g_db, id);
    db_save();
    set_msg("%s desinstalle (%d fichier(s) supprime(s)).", name, removed);
}

// ---------------------------------------------------------------- affichage

static const char *status_tag(Status s) {
    switch (s) {
        case ST_INSTALLED: return "\x1b[32m[installe]\x1b[0m ";
        case ST_UPDATE:    return "\x1b[33m[mise a jour]\x1b[0m";
        case ST_PRESENT:   return "\x1b[36m[present]\x1b[0m  ";
        default:           return "             ";
    }
}

static void print_wrapped(const char *text, int width, int max_lines) {
    int line = 0;
    const char *p = text;
    while (*p && line < max_lines) {
        int len = strlen(p);
        int take = len > width ? width : len;
        if (len > width) {
            int cut = take;
            while (cut > 0 && p[cut] != ' ') cut--;
            if (cut > 0) take = cut;
        }
        printf("  %.*s\n", take, p);
        p += take;
        while (*p == ' ') p++;
        line++;
    }
}

static void draw(void) {
    consoleClear();
    printf("\x1b[1;1H\x1b[36;1m NolekStore v" VERSION "\x1b[0m   github.com/" REPO "\n");
    printf("\x1b[2m%s\x1b[0m\n", "--------------------------------------------------------------------------------");

    if (g_count == 0) {
        printf("\n  Aucune appli dans le catalogue.\n");
    } else {
        if (g_sel < g_top) g_top = g_sel;
        if (g_sel >= g_top + LIST_ROWS) g_top = g_sel - LIST_ROWS + 1;
        for (size_t i = g_top; i < g_count && i < g_top + LIST_ROWS; i++) {
            json_t *a = json_array_get(g_catalog, i);
            char sz[32];
            fmt_size(sz, sizeof(sz), json_number_value(json_object_get(a, "size")));
            bool sel = i == g_sel;
            printf("%s %s %-28.28s v%-10.10s %9s\n",
                   sel ? "\x1b[33;1m>\x1b[0m" : " ",
                   status_tag(app_status(a)),
                   jstr(a, "name", "?"), jstr(a, "version", "?"), sz);
        }
        if (g_count > LIST_ROWS)
            printf("\x1b[2m  (%zu-%zu sur %zu)\x1b[0m\n", g_top + 1,
                   g_top + LIST_ROWS < g_count ? g_top + LIST_ROWS : g_count, g_count);

        json_t *a = json_array_get(g_catalog, g_sel);
        printf("\x1b[23;1H\x1b[2m%s\x1b[0m\n", "--------------------------------------------------------------------------------");
        printf(" \x1b[1m%s\x1b[0m  v%s  par %s  \x1b[2m(%s)\x1b[0m\n", jstr(a, "name", "?"),
               jstr(a, "version", "?"), jstr(a, "author", "?"), jstr(a, "category", ""));
        json_t *rec = json_object_get(g_db, jstr(a, "id", ""));
        if (rec) printf("  Version installee : %s\n", jstr(rec, "version", "?"));
        print_wrapped(jstr(a, "description", ""), 76, 8);
    }

    printf("\x1b[36;1H\x1b[2m%s\x1b[0m\n", "--------------------------------------------------------------------------------");
    printf(" A Installer/MAJ   X Desinstaller   Y Actualiser   Haut/Bas Choisir   + Quitter\n");
    printf("\x1b[40;1H %s\n", g_msg);
    consoleUpdate(NULL);
}

// ---------------------------------------------------------------- main

int main(int argc, char *argv[]) {
    consoleInit(NULL);
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&g_pad);

    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    db_load();

    load_catalog();
    draw();

    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 down = padGetButtonsDown(&g_pad);
        bool redraw = false;

        if (down & HidNpadButton_Plus) break;

        if ((down & (HidNpadButton_Down | HidNpadButton_StickLDown)) && g_count) {
            g_sel = (g_sel + 1) % g_count;
            redraw = true;
        }
        if ((down & (HidNpadButton_Up | HidNpadButton_StickLUp)) && g_count) {
            g_sel = (g_sel + g_count - 1) % g_count;
            redraw = true;
        }
        if ((down & HidNpadButton_Right) && g_count) {
            g_sel = g_sel + LIST_ROWS < g_count ? g_sel + LIST_ROWS : g_count - 1;
            redraw = true;
        }
        if ((down & HidNpadButton_Left) && g_count) {
            g_sel = g_sel > LIST_ROWS ? g_sel - LIST_ROWS : 0;
            redraw = true;
        }
        if ((down & HidNpadButton_A) && g_count) {
            install_app(json_array_get(g_catalog, g_sel));
            redraw = true;
        }
        if ((down & HidNpadButton_X) && g_count) {
            json_t *a = json_array_get(g_catalog, g_sel);
            if (g_confirm == (long)g_sel) {
                uninstall_app(a);
                g_confirm = -1;
            } else {
                g_confirm = (long)g_sel;
                set_msg("\x1b[33mAppuyez encore sur X pour desinstaller %s.\x1b[0m", jstr(a, "name", "?"));
            }
            redraw = true;
        } else if (down & ~(u64)HidNpadButton_X) {
            g_confirm = -1;
        }
        if (down & HidNpadButton_Y) {
            load_catalog();
            redraw = true;
        }

        if (redraw) draw();
        else consoleUpdate(NULL);
    }

    json_decref(g_catalog);
    json_decref(g_db);
    curl_global_cleanup();
    socketExit();
    consoleExit(NULL);
    return 0;
}

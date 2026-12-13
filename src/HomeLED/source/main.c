// HomeLED - allume/eteint en permanence la LED du bouton HOME
// (Joy-Con droit, manette Pro et compatibles).
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define CFG_DIR  "sdmc:/config/HomeLED"
#define CFG_FILE CFG_DIR "/state.txt"
#define MAX_PADS 16

static bool g_on = false;
static int  g_level = 15; // intensite 1..15 (15 = 100%)
static bool g_test = false; // motif "respiration" de test

static void load_state(void) {
    FILE *f = fopen(CFG_FILE, "r");
    if (!f) return;
    int on = 0, lvl = 15;
    if (fscanf(f, "%d %d", &on, &lvl) == 2) {
        g_on = on != 0;
        if (lvl >= 1 && lvl <= 15) g_level = lvl;
    }
    fclose(f);
}

static void save_state(void) {
    mkdir("sdmc:/config", 0777);
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_FILE, "w");
    if (!f) return;
    fprintf(f, "%d %d\n", g_on ? 1 : 0, g_level);
    fclose(f);
}

// Applique l'etat courant a toutes les manettes connectees.
// Renvoie le nombre de manettes touchees, ou -1 en cas d'erreur.
static Result g_last_rc = 0;
static char g_diag[8][96];
static int g_ndiag = 0;

// Essaie les differentes facons d'envoyer le motif. Certaines manettes
// (dont la touche HOME integree de la Switch Lite) n'acceptent que la
// version avec timeout, apparue avec le firmware 9.0.0.
static Result send_pattern(const HidsysNotificationLedPattern *pat, HidsysUniquePadId id, const char **method) {
    static const u64 timeouts[] = {
        365ULL * 24 * 3600 * 1000000000ULL,  // 1 an
        24ULL * 3600 * 1000000000ULL,        // 24 h
        3600ULL * 1000000000ULL,             // 1 h
    };
    static const char *names[] = {"timeout 1 an", "timeout 24 h", "timeout 1 h"};
    Result rc = 0;
    for (int t = 0; t < 3; t++) {
        rc = hidsysSetNotificationLedPatternWithTimeout(pat, id, timeouts[t]);
        if (R_SUCCEEDED(rc)) { *method = names[t]; return rc; }
    }
    Result rc2 = hidsysSetNotificationLedPattern(pat, id);
    if (R_SUCCEEDED(rc2)) { *method = "sans timeout"; return rc2; }
    return rc;
}

static int apply(void) {
    HidsysNotificationLedPattern pattern;
    memset(&pattern, 0, sizeof(pattern)); // tout a 0 = LED eteinte

    if (g_test) {
        // Motif de l'exemple officiel libnx : respiration lente.
        pattern.baseMiniCycleDuration = 0x8;
        pattern.totalMiniCycles = 0x2;
        pattern.totalFullCycles = 0x0;
        pattern.startIntensity = 0x2;
        pattern.miniCycles[0].ledIntensity = 0xF;
        pattern.miniCycles[0].transitionSteps = 0xF;
        pattern.miniCycles[1].ledIntensity = 0x2;
        pattern.miniCycles[1].transitionSteps = 0xF;
    } else if (g_on) {
        // Motif qui boucle a l'infini sur 2 mini-cycles de meme intensite :
        // la LED reste donc allumee en continu.
        pattern.baseMiniCycleDuration = 0xF;   // 187,5 ms
        pattern.totalMiniCycles = 0x1;         // 2 mini-cycles
        pattern.totalFullCycles = 0x0;         // repetition infinie
        pattern.startIntensity = g_level;
        for (int i = 0; i < 2; i++) {
            pattern.miniCycles[i].ledIntensity = g_level;
            pattern.miniCycles[i].transitionSteps = 0x0;
            pattern.miniCycles[i].finalStepDuration = 0xF;
        }
    }

    // Recupere les manettes de chaque joueur + mode portable, sans doublon.
    static const HidNpadIdType npads[] = {
        HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3,
        HidNpadIdType_No4, HidNpadIdType_No5, HidNpadIdType_No6, HidNpadIdType_No7, HidNpadIdType_No8,
    };
    HidsysUniquePadId ids[MAX_PADS];
    s32 count = 0;
    for (size_t n = 0; n < sizeof(npads) / sizeof(npads[0]); n++) {
        HidsysUniquePadId tmp[2] = {0};
        s32 total = 0;
        if (R_FAILED(hidsysGetUniquePadsFromNpad(npads[n], tmp, 2, &total))) continue;
        for (s32 i = 0; i < total && count < MAX_PADS; i++) {
            bool dup = false;
            for (s32 j = 0; j < count; j++) dup |= ids[j].id == tmp[i].id;
            if (!dup) ids[count++] = tmp[i];
        }
    }
    if (count == 0) return -1;

    // Sans timeout : le motif reste actif apres la fermeture de l'appli.
    // Seuls le Joy-Con droit et la manette Pro ont une LED HOME.
    g_last_rc = 0;
    g_ndiag = 0;
    int lit = 0;
    for (s32 i = 0; i < count; i++) {
        HidsysUniquePadType type = HidsysUniquePadType_Embedded;
        HidNpadInterfaceType itf = 0;
        hidsysGetUniquePadType(ids[i], &type);
        hidsysGetUniquePadInterface(ids[i], &itf);
        Result rc = 0;
        const char *method = "";
        bool skip = type == HidsysUniquePadType_LeftController;  // seul pad sans LED HOME
        if (!skip) rc = send_pattern(&pattern, ids[i], &method);
        if (!skip) { if (R_FAILED(rc)) g_last_rc = rc; else lit++; }
        if (g_ndiag < 8) {
            static const char *types[] = {"Integree", "Manette Pro", "Joy-Con droit", "Joy-Con gauche", "Debug"};
            const char *liaison = itf == HidNpadInterfaceType_Bluetooth ? "Bluetooth" :
                                  itf == HidNpadInterfaceType_Rail ? "Rail" :
                                  itf == HidNpadInterfaceType_USB ? "USB" : "Interne";
            char res[48];
            if (skip) snprintf(res, sizeof(res), "pas de LED HOME");
            else if (R_SUCCEEDED(rc)) snprintf(res, sizeof(res), "OK (%s)", method);
            else snprintf(res, sizeof(res), "refuse 0x%x", rc);
            snprintf(g_diag[g_ndiag++], sizeof(g_diag[0]), "  %-15s %-10s %s",
                     type <= 4 ? types[type] : "?", liaison, res);
        }
    }
    (void)lit;
    return count;
}

static void draw(int pads, const char *msg) {
    consoleClear();
    printf("\x1b[1;1H\x1b[36m=== HomeLED v1.3.0 ===\x1b[0m\n\n");
    printf("LED du bouton HOME : %s\n",
           g_on ? "\x1b[32mACTIVEE\x1b[0m" : "\x1b[31mDESACTIVEE\x1b[0m");
    printf("Intensite          : %3d%%  ", g_level * 100 / 15);
    for (int i = 1; i <= 15; i++) printf(i <= g_level ? "#" : "-");
    printf("\n");
    if (pads >= 0) printf("Manettes detectees : %d\n", pads);
    else           printf("\x1b[31mErreur : manettes introuvables\x1b[0m\n");
    for (int i = 0; i < g_ndiag; i++) printf("%s\n", g_diag[i]);
    if (g_last_rc) printf("\x1b[31mCode d'erreur LED : 0x%x\x1b[0m\n", g_last_rc);

    printf("\n  A          Activer / desactiver\n");
    printf("  Haut/Bas   Regler l'intensite\n");
    printf("  Y          Test : faire respirer la LED\n");
    printf("  +          Quitter (l'etat est conserve)\n");

    printf("\x1b[33mNote : apres une mise en veille ou une reconnexion\n"
           "de manette, relancez HomeLED pour reappliquer.\x1b[0m\n");

    if (msg) printf("\n%s\n", msg);
}

int main(int argc, char *argv[]) {
    consoleInit(NULL);
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeAny(&pad);

    Result rc = hidsysInitialize();
    if (R_FAILED(rc)) {
        printf("hidsysInitialize() a echoue : 0x%x\n", rc);
        printf("Firmware 7.0.0+ requis. Appuyez sur + pour quitter.\n");
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            consoleUpdate(NULL);
        }
        consoleExit(NULL);
        return 0;
    }

    load_state();
    int pads = apply(); // reapplique l'etat memorise au lancement
    draw(pads, NULL);

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);

        if (down & HidNpadButton_Plus) break;

        bool changed = false;
        if (down & HidNpadButton_A) {
            g_on = !g_on;
            changed = true;
        }
        if ((down & (HidNpadButton_Up | HidNpadButton_StickLUp)) && g_level < 15) {
            g_level++;
            changed = true;
        }
        if ((down & (HidNpadButton_Down | HidNpadButton_StickLDown)) && g_level > 1) {
            g_level--;
            changed = true;
        }

        if (down & HidNpadButton_Y) {
            g_test = true;
            pads = apply();
            g_test = false;
            draw(pads, "Test envoye : la LED doit s'allumer et s'eteindre doucement.\nAppuyez sur A pour revenir au mode fixe.");
        }

        if (changed) {
            pads = apply();
            save_state();
            draw(pads, NULL);
        }

        consoleUpdate(NULL);
    }

    hidsysExit();
    consoleExit(NULL);
    return 0;
}

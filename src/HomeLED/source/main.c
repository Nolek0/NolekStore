// HomeLED - allume/eteint en permanence la LED du bouton HOME.
// - Switch Lite : la LED est sur une broche GPIO ; le module systeme
//   HomeLED-sys (programme 0x420000000000484C) la garde allumee et lit
//   l'etat dans sdmc:/config/HomeLED/state.txt.
// - Joy-Con droit / manette Pro : motif envoye via hid:sys.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define CFG_DIR  "sdmc:/config/HomeLED"
#define CFG_FILE CFG_DIR "/state.txt"
#define MAX_PADS 16
#define SYS_TID  0x420000000000484CULL
#define SYS_NSP  "sdmc:/atmosphere/contents/420000000000484C/exefs.nsp"
#define SYS_VERSION_FILE CFG_DIR "/module_version.txt"
#define SYS_VERSION      "2.1"   // doit correspondre a MODULE_VERSION dans HomeLED-sys

static bool g_is_lite = false;

static bool g_on = false;
static int  g_level = 15; // intensite 1..15 (15 = 100%)
static bool g_test = false; // motif "respiration" de test
static bool g_flash = false;     // Lite : fondu quand on appuie sur HOME
static bool g_autostart = true;  // Lite : appliquer le reglage au demarrage de la console

static void load_state(void) {
    FILE *f = fopen(CFG_FILE, "r");
    if (!f) return;
    int on = 0, lvl = 15, flash = 0, autostart = 1;
    if (fscanf(f, "%d %d %d %d", &on, &lvl, &flash, &autostart) >= 2) {
        g_on = on != 0;
        if (lvl >= 1 && lvl <= 15) g_level = lvl;
        g_flash = flash != 0;
        g_autostart = autostart != 0;
    }
    fclose(f);
}

static void save_state(void) {
    mkdir("sdmc:/config", 0777);
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_FILE, "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d\n", g_on ? 1 : 0, g_level, g_flash ? 1 : 0, g_autostart ? 1 : 0);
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
        // Joy-Con gauche : pas de LED. Touche integree de la Lite : geree par le module GPIO.
        bool skip = type == HidsysUniquePadType_LeftController ||
                    (g_is_lite && type == HidsysUniquePadType_Embedded);
        if (!skip) rc = send_pattern(&pattern, ids[i], &method);
        if (!skip) { if (R_FAILED(rc)) g_last_rc = rc; else lit++; }
        if (g_ndiag < 8) {
            static const char *types[] = {"Integree", "Manette Pro", "Joy-Con droit", "Joy-Con gauche", "Debug"};
            const char *liaison = itf == HidNpadInterfaceType_Bluetooth ? "Bluetooth" :
                                  itf == HidNpadInterfaceType_Rail ? "Rail" :
                                  itf == HidNpadInterfaceType_USB ? "USB" : "Interne";
            char res[48];
            if (skip && type == HidsysUniquePadType_Embedded) snprintf(res, sizeof(res), "via le module LED");
            else if (skip) snprintf(res, sizeof(res), "pas de LED HOME");
            else if (R_SUCCEEDED(rc)) snprintf(res, sizeof(res), "OK (%s)", method);
            else snprintf(res, sizeof(res), "refuse 0x%x", rc);
            snprintf(g_diag[g_ndiag++], sizeof(g_diag[0]), "  %-15s %-10s %s",
                     type <= 4 ? types[type] : "?", liaison, res);
        }
    }
    (void)lit;
    return count;
}

// ---------------------------------------------------------------- module Lite

static bool sys_running(void) {
    u64 pid = 0;
    return R_SUCCEEDED(pmdmntGetProcessId(&pid, SYS_TID)) && pid != 0;
}

// Demarre le module s'il est installe mais pas lance (pas besoin de redemarrer).
static Result sys_start(bool restart) {
    struct stat st;
    if (stat(SYS_NSP, &st) != 0) return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    if (restart && sys_running()) {
        pmshellTerminateProgram(SYS_TID);
        svcSleepThread(300000000ULL);
    }
    if (sys_running()) return 0;
    NcmProgramLocation loc = {.program_id = SYS_TID, .storageID = NcmStorageId_None};
    u64 pid = 0;
    return pmshellLaunchProgram(0, &loc, &pid);
}

static Result g_sys_rc = 0;

static void draw(int pads, const char *msg) {
    consoleClear();
    printf("\x1b[1;1H\x1b[36m=== HomeLED v2.1.0 ===\x1b[0m\n\n");
    if (g_is_lite) {
        struct stat st;
        bool installed = stat(SYS_NSP, &st) == 0;
        bool running = sys_running();
        printf("Switch Lite        : module LED %s\n",
               running ? "\x1b[32mactif\x1b[0m" :
               installed ? "\x1b[31marrete\x1b[0m" : "\x1b[31mnon installe\x1b[0m");
        if (!installed) printf("\x1b[33m  Reinstallez HomeLED depuis NolekStore pour ajouter le module.\x1b[0m\n");
        else if (!running && g_sys_rc) printf("\x1b[31m  Demarrage du module impossible : 0x%x\x1b[0m\n", g_sys_rc);
    }
    printf("LED du bouton HOME : %s\n",
           g_on ? "\x1b[32mACTIVEE\x1b[0m" : "\x1b[31mDESACTIVEE\x1b[0m");
    if (g_is_lite) {
        printf("Fondu sur HOME     : %s\n", g_flash ? "\x1b[32mACTIVE\x1b[0m" : "\x1b[31mDESACTIVE\x1b[0m");
        printf("Au demarrage       : %s\n", g_autostart ? "\x1b[32mreglage applique\x1b[0m" : "\x1b[31mLED eteinte\x1b[0m");
    }
    printf("Intensite          : %3d%%  ", g_level * 100 / 15);
    for (int i = 1; i <= 15; i++) printf(i <= g_level ? "#" : "-");
    printf("\n");
    if (pads >= 0) printf("Manettes detectees : %d\n", pads);
    else           printf("\x1b[31mErreur : manettes introuvables\x1b[0m\n");
    for (int i = 0; i < g_ndiag; i++) printf("%s\n", g_diag[i]);
    if (g_last_rc) printf("\x1b[31mCode d'erreur LED : 0x%x\x1b[0m\n", g_last_rc);

    printf("\n  A          Activer / desactiver\n");
    printf("  Haut/Bas   Regler l'intensite\n");
    if (g_is_lite) {
        printf("  X          Fondu quand on appuie sur HOME\n");
        printf("  Y          Appliquer au demarrage de la console\n");
        printf("  -          Redemarrer le module LED\n");
    } else {
        printf("  Y          Test : faire respirer la LED\n");
    }
    printf("  +          Quitter (l'etat est conserve)\n");

    if (g_is_lite)
        printf("\n\x1b[33mSur la Lite, la LED reste allumee meme apres avoir quitte\n"
               "HomeLED et apres un redemarrage (eteinte pendant la veille).\x1b[0m\n");
    else
        printf("\n\x1b[33mApres une mise en veille ou une reconnexion de manette,\n"
               "relancez HomeLED pour reappliquer.\x1b[0m\n");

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

    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysProductModel model;
        if (R_SUCCEEDED(setsysGetProductModel(&model))) g_is_lite = model == SetSysProductModel_Hoag;
        setsysExit();
    }
    if (g_is_lite) {
        pmdmntInitialize();
        pmshellInitialize();
    }

    load_state();
    if (g_is_lite) {
        save_state();  // le module lit ce fichier
        // ancien module encore en memoire apres une mise a jour : on le remplace
        char ver[16] = "";
        FILE *vf = fopen(SYS_VERSION_FILE, "r");
        if (vf) { if (!fgets(ver, sizeof(ver), vf)) ver[0] = 0; fclose(vf); }
        ver[strcspn(ver, "\r\n")] = 0;
        g_sys_rc = sys_start(strcmp(ver, SYS_VERSION) != 0);
    }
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

        if (g_is_lite && (down & HidNpadButton_X)) {
            g_flash = !g_flash;
            changed = true;
        }
        if (g_is_lite && (down & HidNpadButton_Y)) {
            g_autostart = !g_autostart;
            changed = true;
        }
        if ((down & HidNpadButton_Minus) && g_is_lite) {
            save_state();
            g_sys_rc = sys_start(true);
            draw(pads, R_SUCCEEDED(g_sys_rc) ? "Module LED redemarre." : "Impossible de redemarrer le module.");
        } else if ((down & HidNpadButton_Y) && !g_is_lite) {
            g_test = true;
            pads = apply();
            g_test = false;
            draw(pads, "Test envoye : la LED doit s'allumer et s'eteindre doucement.\nAppuyez sur A pour revenir au mode fixe.");
        }

        if (changed) {
            save_state();
            if (g_is_lite && !sys_running()) g_sys_rc = sys_start(false);
            pads = apply();
            draw(pads, NULL);
        }

        consoleUpdate(NULL);
    }

    if (g_is_lite) {
        pmshellExit();
        pmdmntExit();
    }
    hidsysExit();
    consoleExit(NULL);
    return 0;
}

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
static int apply(void) {
    HidsysNotificationLedPattern pattern;
    memset(&pattern, 0, sizeof(pattern)); // tout a 0 = LED eteinte

    if (g_on) {
        // baseMiniCycleDuration = 0 et totalFullCycles = 0 :
        // la LED fait un premier mini-cycle puis reste allumee a startIntensity.
        pattern.startIntensity = g_level;
        pattern.miniCycles[0].ledIntensity = g_level;
    }

    HidsysUniquePadId ids[MAX_PADS];
    s32 total = 0;
    memset(ids, 0, sizeof(ids));
    if (R_FAILED(hidsysGetUniquePadIds(ids, MAX_PADS, &total)))
        return -1;

    // Sans timeout : le motif reste actif apres la fermeture de l'appli.
    // Le systeme ignore les manettes sans LED HOME (ex. Joy-Con gauche).
    for (s32 i = 0; i < total; i++)
        hidsysSetNotificationLedPattern(&pattern, ids[i]);

    return total;
}

static void draw(int pads, const char *msg) {
    consoleClear();
    printf("\x1b[1;1H\x1b[36m=== HomeLED v1.0.0 ===\x1b[0m\n\n");
    printf("LED du bouton HOME : %s\n",
           g_on ? "\x1b[32mACTIVEE\x1b[0m" : "\x1b[31mDESACTIVEE\x1b[0m");
    printf("Intensite          : %3d%%  ", g_level * 100 / 15);
    for (int i = 1; i <= 15; i++) printf(i <= g_level ? "#" : "-");
    printf("\n");
    if (pads >= 0) printf("Manettes detectees : %d\n", pads);
    else           printf("\x1b[31mErreur : manettes introuvables\x1b[0m\n");

    printf("\n  A          Activer / desactiver\n");
    printf("  Haut/Bas   Regler l'intensite\n");
    printf("  +          Quitter (l'etat est conserve)\n");

    printf("\n\x1b[33mNote : apres une mise en veille ou une reconnexion\n"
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

// HomeLED-sys : module systeme qui garde allumee la LED de la touche HOME
// de la Switch Lite (Hoag). Sur la Lite, cette LED est branchee sur une
// broche GPIO de la carte mere (code appareil 0x35000065), pas sur la manette.
//
// Etat lu dans sdmc:/config/HomeLED/state.txt : "<allume 0|1> <intensite 1..15>"
// (ecrit par l'appli HomeLED). L'intensite est obtenue par PWM logiciel.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define INNER_HEAP_SIZE   0x40000
#define LED_DEVICE_CODE   0x35000065U
#define GPIO_ACCESS_MODE  3U
#define STATE_FILE        "sdmc:/config/HomeLED/state.txt"
#define TICK_NS           2000000ULL     // 2 ms : PWM a 500 Hz, sans scintillement visible
#define IDLE_NS           100000000ULL   // 100 ms quand aucun PWM n'est necessaire
#define CHECK_EVERY_NS    300000000ULL   // relecture du fichier d'etat

#ifdef __cplusplus
extern "C" {
#endif

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;

void __libnx_initheap(void) {
    static u8 inner_heap[INNER_HEAP_SIZE];
    extern void *fake_heap_start;
    extern void *fake_heap_end;
    fake_heap_start = inner_heap;
    fake_heap_end = inner_heap + sizeof(inner_heap);
}

static bool g_is_lite = false;
static bool g_lbl = false;

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));

    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        SetSysProductModel model;
        if (R_SUCCEEDED(setsysGetProductModel(&model)))
            g_is_lite = model == SetSysProductModel_Hoag;
        setsysExit();
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_FS));
    fsdevMountSdmc();

    if (g_is_lite) {
        gpioInitialize();
        g_lbl = R_SUCCEEDED(lblInitialize());
    }
    smExit();
}

void __appExit(void) {
    if (g_lbl) lblExit();
    if (g_is_lite) gpioExit();
    fsdevUnmountAll();
    fsExit();
}

#ifdef __cplusplus
}
#endif

// ---------------------------------------------------------------- GPIO

static GpioPadSession g_pad;
static bool g_pad_open = false;

static void gpio_close(void) {
    if (g_pad_open) gpioPadClose(&g_pad);
    g_pad_open = false;
}

static bool gpio_open(void) {
    gpio_close();
    if (R_FAILED(gpioOpenSession2(&g_pad, LED_DEVICE_CODE, GPIO_ACCESS_MODE))) return false;
    if (R_FAILED(gpioPadSetDirection(&g_pad, GpioDirection_Output))) {
        gpioPadClose(&g_pad);
        return false;
    }
    g_pad_open = true;
    return true;
}

static bool g_level_out = false;
static bool g_level_valid = false;

static void gpio_set(bool on) {
    if (g_level_valid && g_level_out == on && g_pad_open) return;
    if (!g_pad_open && !gpio_open()) return;
    if (R_FAILED(gpioPadSetValue(&g_pad, on ? GpioValue_High : GpioValue_Low))) {
        // la session peut sauter (veille, branchement USB) : on la rouvre
        if (!gpio_open() || R_FAILED(gpioPadSetValue(&g_pad, on ? GpioValue_High : GpioValue_Low))) {
            g_level_valid = false;
            return;
        }
    }
    g_level_out = on;
    g_level_valid = true;
}

// ---------------------------------------------------------------- etat

static bool g_on = false;
static int g_intensity = 15;
static time_t g_mtime = 0;

static void read_state(void) {
    struct stat st;
    if (stat(STATE_FILE, &st) != 0) {
        g_on = false;
        g_mtime = 0;
        return;
    }
    if (st.st_mtime == g_mtime && g_mtime != 0) return;
    g_mtime = st.st_mtime;
    FILE *f = fopen(STATE_FILE, "r");
    if (!f) return;
    int on = 0, lvl = 15;
    if (fscanf(f, "%d %d", &on, &lvl) >= 1) {
        g_on = on != 0;
        g_intensity = lvl < 1 ? 1 : lvl > 15 ? 15 : lvl;
    }
    fclose(f);
}

static bool screen_on(void) {
    if (!g_lbl) return true;
    LblBacklightSwitchStatus st = LblBacklightSwitchStatus_Enabled;
    if (R_FAILED(lblGetBacklightSwitchStatus(&st))) return true;
    return st != LblBacklightSwitchStatus_Disabled;
}

// ---------------------------------------------------------------- main

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;
    if (!g_is_lite) return 0;  // la LED GPIO n'existe que sur la Switch Lite

    gpio_open();
    u64 last_check = 0;
    u32 acc = 0;
    bool was_screen_on = true;

    while (true) {
        u64 now = armTicksToNs(armGetSystemTick());
        if (now - last_check >= CHECK_EVERY_NS || last_check == 0) {
            last_check = now;
            // le fichier est relu meme si mtime n'a pas change de seconde
            g_mtime = 0;
            read_state();

            bool scr = screen_on();
            if (scr && !was_screen_on) {
                // sortie de veille : le systeme a pu reprendre la broche
                gpio_open();
                g_level_valid = false;
            }
            was_screen_on = scr;
        }

        if (!g_on || !was_screen_on) {
            gpio_set(false);
            svcSleepThread(IDLE_NS);
            continue;
        }
        if (g_intensity >= 15) {
            gpio_set(true);
            svcSleepThread(IDLE_NS);
            continue;
        }

        // PWM delta-sigma du 1er ordre : rapport cyclique = intensite / 15
        acc += (u32)g_intensity;
        bool level = false;
        if (acc >= 15) {
            acc -= 15;
            level = true;
        }
        gpio_set(level);
        svcSleepThread(TICK_NS);
    }
    return 0;
}

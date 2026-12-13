// HomeLED-sys : module systeme qui garde allumee la LED de la touche HOME
// de la Switch Lite (Hoag). Sur la Lite, cette LED est branchee sur une
// broche GPIO de la carte mere (code appareil 0x35000065), pas sur la manette.
//
// Etat lu dans sdmc:/config/HomeLED/state.txt :
//   "<allume 0|1> <intensite 1..15> <fondu HOME 0|1> <demarrage auto 0|1>"
// (ecrit par l'appli HomeLED). L'intensite et les fondus sont obtenus par PWM logiciel.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define INNER_HEAP_SIZE   0x40000
#define LED_DEVICE_CODE   0x35000065U
#define GPIO_ACCESS_MODE  3U
#define STATE_FILE        "sdmc:/config/HomeLED/state.txt"
#define VERSION_FILE      "sdmc:/config/HomeLED/module_version.txt"
#define MODULE_VERSION    "2.1"
#define TICK_NS           2000000ULL     // 2 ms : PWM a 500 Hz, sans scintillement visible
#define IDLE_NS           100000000ULL   // 100 ms quand aucun PWM n'est necessaire
#define POLL_NS           20000000ULL    // 20 ms : surveillance de la touche HOME
#define CHECK_EVERY_NS    300000000ULL   // relecture du fichier d'etat
#define BOOT_WINDOW_NS    90000000000ULL // lance moins de 90 s apres l'allumage = demarrage auto
// Fondu HOME : montee, maintien, puis extinction douce (en ms)
#define FLASH_UP_MS       120
#define FLASH_HOLD_MS     250
#define FLASH_DOWN_MS     1100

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
static bool g_hid = false;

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
        // Lecture passive de l'etat de la touche HOME (memoire partagee hid) :
        // on ne prend pas l'evenement HOME, le menu HOME continue de marcher normalement.
        if (R_SUCCEEDED(hidInitialize())) {
            g_hid = true;
            if (R_SUCCEEDED(hidsysInitialize())) {
                hidsysActivateHomeButton();
                hidsysExit();
            }
        }
    }
    smExit();
}

void __appExit(void) {
    if (g_hid) hidExit();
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
static bool g_flash = false;
static bool g_autostart = true;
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
    int on = 0, lvl = 15, flash = 0, autostart = 1;
    if (fscanf(f, "%d %d %d %d", &on, &lvl, &flash, &autostart) >= 1) {
        g_on = on != 0;
        g_intensity = lvl < 1 ? 1 : lvl > 15 ? 15 : lvl;
        g_flash = flash != 0;
        g_autostart = autostart != 0;
    }
    fclose(f);
}

static bool screen_on(void) {
    if (!g_lbl) return true;
    LblBacklightSwitchStatus st = LblBacklightSwitchStatus_Enabled;
    if (R_FAILED(lblGetBacklightSwitchStatus(&st))) return true;
    return st != LblBacklightSwitchStatus_Disabled;
}

// ---------------------------------------------------------------- touche HOME

static u64 g_home_sample = 0;
static bool g_home_down = false;

// Renvoie true au moment ou la touche HOME vient d'etre enfoncee.
static bool home_pressed(void) {
    if (!g_hid) return false;
    HidHomeButtonState st;
    if (hidGetHomeButtonStates(&st, 1) == 0) return false;
    bool down = st.buttons != 0;
    bool fresh = st.sampling_number != g_home_sample;
    g_home_sample = st.sampling_number;
    bool pressed = fresh && down && !g_home_down;
    g_home_down = down;
    return pressed;
}

// Luminosite du fondu (0..255) a l'instant t (ms depuis l'appui), -1 si fini.
static int flash_level(u64 t_ms) {
    float x;
    if (t_ms < FLASH_UP_MS) x = (float)t_ms / FLASH_UP_MS;
    else if (t_ms < FLASH_UP_MS + FLASH_HOLD_MS) x = 1.0f;
    else if (t_ms < FLASH_UP_MS + FLASH_HOLD_MS + FLASH_DOWN_MS)
        x = 1.0f - (float)(t_ms - FLASH_UP_MS - FLASH_HOLD_MS) / FLASH_DOWN_MS;
    else return -1;
    return (int)(255.0f * x * x);  // courbe au carre : le fondu parait regulier a l'oeil
}

// ---------------------------------------------------------------- main

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;
    if (!g_is_lite) return 0;  // la LED GPIO n'existe que sur la Switch Lite

    read_state();
    // Lance par Atmosphere au demarrage alors que l'option est coupee : on s'arrete.
    // (L'appli HomeLED relance le module quand on l'ouvre.)
    if (!g_autostart && armTicksToNs(armGetSystemTick()) < BOOT_WINDOW_NS) return 0;

    // indique a l'appli quelle version du module tourne
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/HomeLED", 0777);
    FILE *vf = fopen(VERSION_FILE, "w");
    if (vf) { fputs(MODULE_VERSION "\n", vf); fclose(vf); }

    gpio_open();
    u64 last_check = 0;
    u64 flash_start = 0;
    bool flashing = false;
    u32 acc = 0;
    bool was_screen_on = true;

    while (true) {
        u64 now = armTicksToNs(armGetSystemTick());
        if (now - last_check >= CHECK_EVERY_NS || last_check == 0) {
            last_check = now;
            g_mtime = 0;  // relu a chaque fois (mtime n'a qu'une precision d'une seconde)
            read_state();

            bool scr = screen_on();
            if (scr && !was_screen_on) {
                // sortie de veille : le systeme a pu reprendre la broche
                gpio_open();
                g_level_valid = false;
            }
            was_screen_on = scr;
        }

        if (g_flash && was_screen_on && home_pressed()) {
            flashing = true;
            flash_start = now;
        }

        // luminosite voulue (0..255) : fixe + fondu HOME eventuel
        int duty = g_on ? g_intensity * 17 : 0;
        if (flashing) {
            int f = flash_level((now - flash_start) / 1000000ULL);
            if (f < 0) flashing = false;
            else if (f > duty) duty = f;
        }
        if (!was_screen_on) duty = 0;

        if (duty <= 0 || duty >= 255) {
            gpio_set(duty >= 255);
            // tant que le fondu HOME est actif, on surveille la touche plus souvent
            svcSleepThread(g_flash ? POLL_NS : IDLE_NS);
            continue;
        }

        // PWM delta-sigma du 1er ordre : rapport cyclique = duty / 255
        acc += (u32)duty;
        bool level = false;
        if (acc >= 255) {
            acc -= 255;
            level = true;
        }
        gpio_set(level);
        svcSleepThread(TICK_NS);
    }
    return 0;
}

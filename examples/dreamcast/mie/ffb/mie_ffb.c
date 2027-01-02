/* KallistiOS ##version##

   mie_ffb.c
   Copyright (C) 2026 Ruslan Rostovtsev

   Exercise a drive board. The left trigger selects the game profile.
   Controls are the pad and the mapped JVS buttons.
*/

#include <stdio.h>

#include <kos.h>
#include <kos/init.h>

#if defined(_arch_sub_naomi)
#include <dc/minifont.h>
#define bfont_draw(a,b,c,d) minifont_draw((a),(b),(d))
#else
#include <dc/biosfont.h>
#endif
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/maple/mie.h>
#include <dc/pvr.h>

KOS_INIT_FLAGS(INIT_DEFAULT | INIT_MIE);

#define UI_FONT_W          12
#define UI_FONT_H          24
#define UI_LINE_MAX        80
#define UI_ROW_MAX         16

#define FFB_POWER_COUNT    4
#define FFB_POWER_INIT     0
#define FFB_DAMPER_COUNT   3
#define FFB_GAIN_MAX       15
#define FFB_GAIN_INIT      10
#define FFB_RUMBLE_LEVEL   63
#define FFB_TORQUE_MAX     7
#define FFB_DAMPER_OFF     0x80
#define FFB_DAMPER_MID     0xA0
#define FFB_DAMPER_HIGH    0xC0
#define FFB_TRIG_EDGE      128
#define STICK_DEAD         48
#define STICK_CENTER       16
#define STICK_LIMIT        127
#define RALLY_STEP_MAX     63
#define MANUAL_NONE        0xFF
#define MANUAL_REFRESH_MS  50
#define STICK_SPRING_OFF_MS 1500
#define BOARD_DOWN         0
#define BOARD_INIT         1
#define BOARD_READY        2
#define BOARD_FAIL         3

static const uint8_t ffb_power[FFB_POWER_COUNT] = {
    60, 80, 90, 100
};

static const uint8_t ffb_damper[FFB_DAMPER_COUNT] = {
    FFB_DAMPER_OFF, FFB_DAMPER_MID, FFB_DAMPER_HIGH
};

static const mie_ffb_profile_t ffb_profile[] = {
    MIE_FFB_PROFILE_F355,
    MIE_FFB_PROFILE_18WHEELER,
    // MIE_FFB_PROFILE_TOKYO_BUS,
    // MIE_FFB_PROFILE_JAMBO,
    MIE_FFB_PROFILE_RALLY2,
    MIE_FFB_PROFILE_NASCAR,
    MIE_FFB_PROFILE_DAYTONA2
    // MIE_FFB_PROFILE_SCUD,
    // MIE_FFB_PROFILE_DIRT_DEVILS,
    // MIE_FFB_PROFILE_ECA,
    // MIE_FFB_PROFILE_INDY500,
    // MIE_FFB_PROFILE_TOURING_CAR,
    // MIE_FFB_PROFILE_OVER_REV,
    // MIE_FFB_PROFILE_SUPER_GT,
    // MIE_FFB_PROFILE_LE_MANS,
};

static const char *const ffb_profile_name[] = {
    "F355 Challenge (2)",
    "18 Wheeler",
    // "Tokyo Bus",
    // "Jambo Safari",
    "Sega Rally 2",
    "Nascar",
    "Daytona 2"
    // "Scud Race",
    // "Dirt Devils",
    // "ECA",
    // "Indy 500",
    // "Touring Car",
    // "Over Rev",
    // "Super GT",
    // "Le Mans 24",
};

#define FFB_PROFILE_COUNT  ((uint8_t)(sizeof(ffb_profile) / sizeof(ffb_profile[0])))

static pvr_ptr_t ui_font_tex;

static uint8_t profile_i;
static uint8_t gain = FFB_GAIN_INIT;
static mie_ffb_spring_t speed = MIE_FFB_SPRING_MEDIUM;
static uint8_t power_i = FFB_POWER_INIT;
static uint8_t damper_i;
static int8_t torque;
static int board_up;
static volatile int board_state = BOARD_DOWN;
static volatile int init_busy;
static volatile uint8_t want_i;
static mutex_t board_mtx = MUTEX_INITIALIZER;
static const char *note = "";
static int pad_joyx;
static uint8_t manual_cmd = MANUAL_NONE;
static uint32_t manual_ms;

static const char *port_mode_name(mie_port0_mode_t mode) {
    switch(mode) {
    case MIE_PORT0_JVS:
        return "JVS";
    case MIE_PORT0_MAPLE:
        return "Maple";
    default:
        return "unknown";
    }
}

static const char *speed_name(mie_ffb_spring_t table) {
    switch(table) {
    case MIE_FFB_SPRING_ABRUPT:
        return "abrupt";
    case MIE_FFB_SPRING_LIGHT:
        return "light";
    case MIE_FFB_SPRING_MEDIUM:
        return "medium";
    case MIE_FFB_SPRING_HIGH:
        return "high";
    default:
        return "?";
    }
}

static void ui_font_init(void) {
    uint16_t *vram;
    int x, y;

    ui_font_tex = pvr_mem_malloc(256 * 256 * 2);
    vram = (uint16_t *)ui_font_tex;

    for(y = 0; y < 8; y++) {
        for(x = 0; x < 16; x++) {
            bfont_draw(vram, 256, 0, y * 16 + x);
            vram += 16;
        }
        vram += 23 * 256;
    }
}

static void ui_draw_char(float x1, float y1, int c) {
    pvr_vertex_t vert;
    int ix, iy;
    float u1, v1, u2, v2;

    if(c == ' ') {
        return;
    }

    if(!(c > ' ' && c < 127)) {
        return;
    }

    ix = (c % 16) * 16;
    iy = (c / 16) * 24;
    u1 = ix * 1.0f / 256.0f;
    v1 = iy * 1.0f / 256.0f;
    u2 = (ix + 12) * 1.0f / 256.0f;
    v2 = (iy + 24) * 1.0f / 256.0f;

    vert.flags = PVR_CMD_VERTEX;
    vert.x = x1;
    vert.y = y1 + UI_FONT_H;
    vert.z = 1.0f;
    vert.u = u1;
    vert.v = v2;
    vert.argb = PVR_PACK_COLOR(1.0f, 1.0f, 1.0f, 1.0f);
    vert.oargb = 0;
    pvr_prim(&vert, sizeof(vert));

    vert.x = x1;
    vert.y = y1;
    vert.u = u1;
    vert.v = v1;
    pvr_prim(&vert, sizeof(vert));

    vert.x = x1 + UI_FONT_W;
    vert.y = y1 + UI_FONT_H;
    vert.u = u2;
    vert.v = v2;
    pvr_prim(&vert, sizeof(vert));

    vert.flags = PVR_CMD_VERTEX_EOL;
    vert.x = x1 + UI_FONT_W;
    vert.y = y1;
    vert.u = u2;
    vert.v = v1;
    pvr_prim(&vert, sizeof(vert));
}

static void ui_draw_str(float x, float y, const char *str) {
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t poly;
    int i, len;

    if(!str || !str[0]) {
        return;
    }

    len = (int)strlen(str);

    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY,
                     PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_NONTWIDDLED,
                     256, 256, ui_font_tex, PVR_FILTER_NONE);
    pvr_poly_compile(&poly, &cxt);
    pvr_prim(&poly, sizeof(poly));

    for(i = 0; i < len; i++) {
        ui_draw_char(x, y, str[i]);
        x += UI_FONT_W;
    }
}

static void ui_draw(const char lines[][UI_LINE_MAX], int count) {
    float x = 8.0f;
    float y = 8.0f;
    int i;

    pvr_wait_ready();
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_TR_POLY);

    for(i = 0; i < count; i++) {
        ui_draw_str(x, y, lines[i]);
        y += UI_FONT_H;
    }

    pvr_list_finish();
    pvr_scene_finish();
}

static int edge(uint32_t btns, uint32_t old, uint32_t bit) {
    return (btns & bit) && !(old & bit);
}

static uint32_t poll_buttons(int *ltrig, int *rtrig, int *joyx) {
    uint32_t btns = 0;
    int have_joy;

    *ltrig = 0;
    *rtrig = 0;
    *joyx = 0;
    have_joy = 0;

    MAPLE_FOREACH_BEGIN(MAPLE_FUNC_CONTROLLER, cont_state_t, c)
        if(c) {
            btns |= c->buttons;
            if(c->ltrig >= FFB_TRIG_EDGE) {
                *ltrig = 1;
            }
            if(c->rtrig >= FFB_TRIG_EDGE) {
                *rtrig = 1;
            }
            if(!have_joy) {
                *joyx = c->joyx;
                have_joy = 1;
            }
        }
    MAPLE_FOREACH_END()

    MAPLE_FOREACH_BEGIN(MAPLE_FUNC_MIE, mie_state_t, ms)
        if(ms) {
            btns |= ms->cont.buttons;
            if(ms->cont.ltrig >= FFB_TRIG_EDGE) {
                *ltrig = 1;
            }
            if(ms->cont.rtrig >= FFB_TRIG_EDGE) {
                *rtrig = 1;
            }
        }
    MAPLE_FOREACH_END()

    return btns;
}

static int profile_is_rally(void) {
    mie_ffb_profile_t profile;

    profile = ffb_profile[profile_i];
    return profile == MIE_FFB_PROFILE_RALLY2
        || profile == MIE_FFB_PROFILE_NASCAR;
}

static int profile_is_daytona(void) {
    return ffb_profile[profile_i] == MIE_FFB_PROFILE_DAYTONA2;
}

static int commit_spring(uint8_t next_gain, mie_ffb_spring_t next_speed) {
    if(profile_is_rally()) {
        note = "no spring on this profile";
        return 0;
    }
    if(!mie_ffb_set_spring(next_gain, next_speed)) {
        note = "spring write failed";
        return 0;
    }
    gain = next_gain;
    speed = next_speed;
    note = "";
    return 1;
}

static int commit_damper(uint8_t index) {
    if(profile_is_rally() || profile_is_daytona()) {
        note = "no damper on this profile";
        return 0;
    }
    if(!mie_ffb_set_damper(ffb_damper[index])) {
        note = "damper write failed";
        return 0;
    }
    damper_i = index;
    note = "";
    return 1;
}

static int commit_power(uint8_t index) {
    if(!mie_ffb_set_power(ffb_power[index])) {
        note = "power write failed";
        return 0;
    }
    power_i = index;
    note = "";
    return 1;
}

static int stick_mag(int joyx) {
    int axis;
    int mag;

    axis = joyx;
    if(axis < 0) {
        axis = -axis;
    }
    if(axis <= STICK_DEAD) {
        return 0;
    }
    mag = (axis - STICK_DEAD) * RALLY_STEP_MAX / (STICK_LIMIT - STICK_DEAD);
    if(mag < 1) {
        mag = 1;
    }
    if(mag > RALLY_STEP_MAX) {
        mag = RALLY_STEP_MAX;
    }
    return mag;
}

static int stick_steps(int joyx) {
    int mag;

    mag = stick_mag(joyx);
    if(mag == 0) {
        return 0;
    }
    if(joyx < 0) {
        return -mag;
    }
    return mag;
}

static int drive_output(int joyx, uint32_t now) {
    int steps;
    int held;
    int axis;
    static int sent_steps;
    static int stick_manual;
    static int stick_rest;
    static uint32_t stick_idle_ms;

    held = stick_mag(joyx) != 0;
    if(held) {
        stick_manual = 1;
        stick_rest = 0;
        steps = stick_steps(joyx);
        if(steps == sent_steps
                && (uint32_t)(now - manual_ms) < MANUAL_REFRESH_MS) {
            return 1;
        }
        if(!mie_ffb_drive((int8_t)steps)) {
            note = "stick write failed";
            return 1;
        }
        sent_steps = steps;
        manual_cmd = mie_ffb_fx()->cmd;
        manual_ms = now;
        return 1;
    }

    if(stick_manual) {
        axis = joyx;
        if(axis < 0) {
            axis = -axis;
        }
        if(axis > STICK_CENTER) {
            stick_rest = 0;
        }
        else if(!stick_rest) {
            stick_rest = 1;
            stick_idle_ms = now;
        }
        if(!stick_rest || (uint32_t)(now - stick_idle_ms) < STICK_SPRING_OFF_MS) {
            if(sent_steps != 0) {
                if(profile_is_daytona()) {
                    if(!commit_spring(gain, speed)) {
                        return 1;
                    }
                }
                else if(!mie_ffb_drive(0)) {
                    note = "stick write failed";
                    return 1;
                }
                sent_steps = 0;
                manual_cmd = mie_ffb_fx()->cmd;
                manual_ms = now;
            }
            return 1;
        }
        stick_manual = 0;
        stick_rest = 0;
    }

    sent_steps = 0;
    manual_cmd = mie_ffb_fx()->cmd;
    return 0;
}

static int commit_torque(int8_t steps) {
    if(!mie_ffb_set_torque(steps)) {
        note = "torque write failed";
        return 0;
    }
    torque = steps;
    note = "";
    return 1;
}

static int profile_is_rally_id(mie_ffb_profile_t profile) {
    return profile == MIE_FFB_PROFILE_RALLY2
        || profile == MIE_FFB_PROFILE_NASCAR;
}

static int board_start(uint8_t index) {
    uint8_t reply;
    mie_ffb_profile_t profile;

    reply = 0;
    profile = ffb_profile[index];
    if(!mie_ffb_set_profile(profile)) {
        note = "profile rejected";
        return 0;
    }
    if(!mie_ffb_start(ffb_power[power_i])) {
        reply = mie_ffb_reply();
        printf("mie ffb: %s start failed, reply %02x\n",
               ffb_profile_name[index], reply);
        note = "start failed, A retries";
        return 0;
    }
    if(!profile_is_rally_id(profile)
            && !mie_ffb_set_spring(gain, speed)) {
        note = "spring write failed";
        return 0;
    }
    if(!profile_is_rally_id(profile)
            && profile != MIE_FFB_PROFILE_DAYTONA2
            && !mie_ffb_set_damper(ffb_damper[damper_i])) {
        note = "damper write failed";
        return 0;
    }
    printf("mie ffb: %s started\n", ffb_profile_name[index]);
    note = "";
    return 1;
}

static void *board_worker(void *arg) {
    uint8_t index;
    int ok;

    (void)arg;
    for(;;) {
        mutex_lock(&board_mtx);
        index = want_i;
        mutex_unlock(&board_mtx);
        ok = board_start(index);
        mutex_lock(&board_mtx);
        if(want_i != index) {
            mutex_unlock(&board_mtx);
            continue;
        }
        board_up = ok;
        board_state = ok ? BOARD_READY : BOARD_FAIL;
        init_busy = 0;
        mutex_unlock(&board_mtx);
        return NULL;
    }
}

static void request_board(void) {
    int start;

    mutex_lock(&board_mtx);
    want_i = profile_i;
    board_up = 0;
    board_state = BOARD_INIT;
    start = !init_busy;
    if(start) {
        init_busy = 1;
    }
    mutex_unlock(&board_mtx);
    if(start && !thd_create(1, board_worker, NULL)) {
        mutex_lock(&board_mtx);
        init_busy = 0;
        board_state = BOARD_FAIL;
        mutex_unlock(&board_mtx);
        note = "start failed, A retries";
    }
}

static void select_profile(uint8_t index) {
    profile_i = index;
    torque = 0;
    note = "";
    request_board();
}

static void on_buttons(uint32_t btns, uint32_t old, int ltrig, int old_ltrig,
                       int rtrig, int old_rtrig) {
    if(ltrig && !old_ltrig) {
        select_profile((uint8_t)((profile_i + 1) % FFB_PROFILE_COUNT));
        return;
    }

    if(edge(btns, old, CONT_A)) {
        if(board_state == BOARD_FAIL) {
            request_board();
        }
        else if(board_state == BOARD_READY) {
            uint8_t level;

            level = FFB_RUMBLE_LEVEL;
            if(profile_is_daytona() && mie_ffb_fx()->rumble != 0) {
                level = 0;
            }
            if(!mie_ffb_set_rumble(level)) {
                note = "rumble write failed";
            }
            else {
                note = "";
            }
        }
    }

    if(board_state != BOARD_READY) {
        return;
    }

    if(edge(btns, old, CONT_DPAD_UP) && gain < FFB_GAIN_MAX) {
        commit_spring((uint8_t)(gain + 1), speed);
    }
    if(edge(btns, old, CONT_DPAD_DOWN) && gain > 0) {
        commit_spring((uint8_t)(gain - 1), speed);
    }
    if(edge(btns, old, CONT_DPAD_RIGHT)) {
        if(speed == MIE_FFB_SPRING_HIGH) {
            commit_spring(gain, MIE_FFB_SPRING_ABRUPT);
        }
        else {
            commit_spring(gain, (mie_ffb_spring_t)(speed + 1));
        }
    }
    if(edge(btns, old, CONT_DPAD_LEFT)) {
        if(speed == MIE_FFB_SPRING_ABRUPT) {
            commit_spring(gain, MIE_FFB_SPRING_HIGH);
        }
        else {
            commit_spring(gain, (mie_ffb_spring_t)(speed - 1));
        }
    }
    if(edge(btns, old, CONT_B)) {
        commit_damper((uint8_t)((damper_i + 1) % FFB_DAMPER_COUNT));
    }
    if(edge(btns, old, CONT_X) && torque > -FFB_TORQUE_MAX) {
        commit_torque((int8_t)(torque - 1));
    }
    if(edge(btns, old, CONT_Y) && torque < FFB_TORQUE_MAX) {
        commit_torque((int8_t)(torque + 1));
    }
    if(rtrig && !old_rtrig) {
        commit_power((uint8_t)((power_i + 1) % FFB_POWER_COUNT));
    }
}

static int ui_build(mie_state_t *st, char lines[][UI_LINE_MAX]) {
    const mie_ffb_fx_t *fx;
    uint32_t outs;
    uint8_t reply;
    int n;

    n = 0;
    fx = mie_ffb_fx();
    reply = mie_ffb_reply();

    snprintf(lines[n++], UI_LINE_MAX, "profile: %s",
             ffb_profile_name[profile_i]);
    snprintf(lines[n++], UI_LINE_MAX, "port A: %s",
             port_mode_name(mie_port0_mode()));

    if(!st) {
        snprintf(lines[n++], UI_LINE_MAX, "No MIE device");
        snprintf(lines[n++], UI_LINE_MAX, "L profile  START exit");
        return n;
    }

    if(board_state == BOARD_INIT) {
        snprintf(lines[n++], UI_LINE_MAX,
                 "initializing  reply %02x", reply);
    }
    else if(board_state == BOARD_READY) {
        snprintf(lines[n++], UI_LINE_MAX,
                 "ready  reply %02x active %d",
                 reply, fx->active ? 1 : 0);
    }
    else if(board_state == BOARD_FAIL) {
        snprintf(lines[n++], UI_LINE_MAX, "failed  A retries");
    }
    else {
        snprintf(lines[n++], UI_LINE_MAX, "down  A starts the board");
    }

    snprintf(lines[n++], UI_LINE_MAX,
             "power %u  spring %u %s",
             fx->power_pct, fx->spring_gain,
             speed_name((mie_ffb_spring_t)fx->spring_speed));
    snprintf(lines[n++], UI_LINE_MAX,
             "damper %02x  torque %d",
             fx->damper, fx->torque);
    snprintf(lines[n++], UI_LINE_MAX, "wheel %u", st->jvs.wheel);
    outs = mie_jvs_get_outputs();
    snprintf(lines[n++], UI_LINE_MAX, "out=0x%08lx  cmd %02x",
             (unsigned long)outs, fx->cmd);
    snprintf(lines[n++], UI_LINE_MAX, "in %04x %04x  wh %04x",
             st->jvs.p1.raw, st->jvs.p2.raw, st->jvs.wheel);
    if(stick_mag(pad_joyx) == 0) {
        snprintf(lines[n++], UI_LINE_MAX, "stick %d  spring %02x",
                 pad_joyx, manual_cmd);
    }
    else {
        snprintf(lines[n++], UI_LINE_MAX, "stick %d  motor %02x",
                 pad_joyx, manual_cmd);
    }
    if(note[0] != '\0') {
        snprintf(lines[n++], UI_LINE_MAX, "%s", note);
    }
    snprintf(lines[n++], UI_LINE_MAX, "U/D spring  L/R slope  R power");
    snprintf(lines[n++], UI_LINE_MAX, "A rumble  B damper  X/Y bias");
    snprintf(lines[n++], UI_LINE_MAX, "stick drives  center uses settings");
    return n;
}

int main(int argc, char *argv[]) {
    char lines[UI_ROW_MAX][UI_LINE_MAX];
    uint32_t old_btns;
    int old_ltrig;
    int old_rtrig;
    int count;

    (void)argc;
    (void)argv;

    pvr_init_defaults();
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    ui_font_init();

    request_board();
    old_btns = 0;
    old_ltrig = 0;
    old_rtrig = 0;

    for(;;) {
        mie_state_t *st;
        uint32_t btns;
        int ltrig;
        int rtrig;
        int joyx;
        uint32_t now;

        btns = poll_buttons(&ltrig, &rtrig, &joyx);
        pad_joyx = joyx;
        on_buttons(btns, old_btns, ltrig, old_ltrig, rtrig, old_rtrig);

        if(edge(btns, old_btns, CONT_START)) {
            while(board_state == BOARD_INIT) {
                thd_pass();
            }
            break;
        }

        old_btns = btns;
        old_ltrig = ltrig;
        old_rtrig = rtrig;
        st = NULL;

        MAPLE_FOREACH_BEGIN(MAPLE_FUNC_MIE, mie_state_t, ms)
            if(ms) {
                st = ms;
            }
        MAPLE_FOREACH_END()

        now = (uint32_t)timer_ms_gettime64();

        if(board_state == BOARD_READY) {
            drive_output(joyx, now);
        }

        count = ui_build(st, lines);
        ui_draw(lines, count);
    }

    if(board_up) {
        mie_ffb_stop();
    }

    pvr_mem_free(ui_font_tex);
    return 0;
}

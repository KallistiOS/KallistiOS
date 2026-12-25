/* KallistiOS ##version##

   mie_ffb.c
   Copyright (C) 2026 Ruslan Rostovtsev

   Sega drive board behind a JVS I/O Type 2 (837-13844).

   The drive board is a Z80 with one command byte and one status byte.
   It does not speak JVS. Model 3 cabinets wired that pair to their own
   I/O. NAOMI has no such port, so the same eight bits sit on the JVS
   board: the command on general-purpose outputs, the status on player
   switches. MIE only carries the JVS frame. This file turns a logical
   command into that output mask and the switch words back into the
   status byte. The wheel angle is a separate JVS analog channel.

   Command: invert, bit-reverse, place on outputs 14..21. Status:
   SW13..SW16 of both players, active low, packed into one byte and
   bit-reversed.

   The opcodes belong to the drive board EPROM, which is why a Model 3
   or Hikaru ROM still runs on a NAOMI I/O. EPR-21867 (F355) and EPR-23000
   (18 Wheeler) are the NAOMI programs. EPR-20512 (Sega Rally 2) and
   EPR-20985 (Daytona USA 2) are Model 3 programs. EPR-20512 (Nascar Arcade)
   is the Hikaru program.
*/

#include <stdint.h>
#include <stdbool.h>

#include <dc/maple.h>
#include <dc/maple/mie.h>
#include <dc/math.h>

#include "mie_internal.h"

#include <kos/dbglog.h>
#include <kos/regfield.h>
#include <kos/thread.h>
#include <kos/timer.h>

#define MIE_FFB_POWER_MAX          100
#define MIE_FFB_PCT_60             60
#define MIE_FFB_PCT_80             80
#define MIE_FFB_PCT_90             90
#define MIE_FFB_PCT_100            100
#define MIE_FFB_SPRING_GAIN_MAX    15
#define MIE_FFB_SPRING_SPEED_MAX   3
#define MIE_FFB_TORQUE_STEP_MAX    7
#define MIE_FFB_DAMPER_OFF         0x80
#define MIE_FFB_DAMPER_HI_INIT     (MIE_FFB_DAMPER_OFF >> 4)
#define MIE_FFB_NIBBLE_MASK        0x0F
#define MIE_FFB_HIGH_NIBBLE        0xF0

#define MIE_FFB_OUT_FIRST          14
#define MIE_FFB_OUT_BITS           8
#define MIE_FFB_OUT_SHIFT          (31 - (MIE_FFB_OUT_FIRST + MIE_FFB_OUT_BITS - 1))
#define MIE_FFB_OUT_MASK           GENMASK(31 - MIE_FFB_OUT_FIRST, MIE_FFB_OUT_SHIFT)
#define MIE_FFB_STATUS_MASK        0xF0

#define MIE_FFB_CMD_STOP           0xFF
#define MIE_FFB_CMD_NONE           MIE_FFB_CMD_STOP
#define MIE_FFB_CMD_ENABLE         0xFE
#define MIE_FFB_CMD_PING           0xF1
#define MIE_FFB_CMD_TEST           0xF0
#define MIE_FFB_PING_ACK           0x10
#define MIE_FFB_SETTLE_MS          50
#define MIE_FFB_FLAG_RUN           0x00
#define MIE_FFB_FLAG_FAIL          0x08
#define MIE_FFB_FLAG_STOP          0x10
#define MIE_FFB_HOME_MS            20000
#define MIE_FFB_HOME_STABLE_MS     200
#define MIE_FFB_PING_WAIT_MS       2000
#define MIE_FFB_START_MS           30000
#define MIE_FFB_CMD_POWER_100      0xFA
#define MIE_FFB_CMD_POWER_90       0xFB
#define MIE_FFB_CMD_POWER_80       0xFC
#define MIE_FFB_CMD_POWER_60       0xFD
#define MIE_FFB_F355_SPLIT_60      70
#define MIE_FFB_F355_SPLIT_80      85
#define MIE_FFB_F355_SPLIT_90      95
#define MIE_FFB_CMD_SPRING         0x40
#define MIE_FFB_CMD_SPRING_LAST    0x7F
#define MIE_FFB_SPEED_SHIFT        4
#define MIE_FFB_SPEED_MASK         3
#define MIE_FFB_CMD_RUMBLE         0x80
#define MIE_FFB_CMD_RUMBLE_LAST    0xBF
#define MIE_FFB_RUMBLE_MAX         63
#define MIE_FFB_RUMBLE_SPAN        62
#define MIE_FFB_CMD_DAMPER_LO      0xC0
#define MIE_FFB_CMD_DAMPER_HI      0xD0
#define MIE_FFB_CMD_TORQUE         0xE0
#define MIE_FFB_CMD_TORQUE_POS     0xE8
#define MIE_FFB_CMD_TORQUE_LAST    0xEF

#define MIE_FFB_CMD_18W_RATE_LAST  0x3F
#define MIE_FFB_CMD_18W_GAIN       MIE_FFB_CMD_SPRING
#define MIE_FFB_CMD_18W_GAIN_LAST  (MIE_FFB_CMD_18W_GAIN + MIE_FFB_NIBBLE_MASK)
#define MIE_FFB_CMD_18W_CENTER_ADD 0x50
#define MIE_FFB_CMD_18W_CURVE      0x60
#define MIE_FFB_CMD_18W_CURVE_LAST 0x6F
#define MIE_FFB_CMD_18W_CENTER_SUB 0x70
#define MIE_FFB_18W_CURVE_MASK     0x07
#define MIE_FFB_18W_CURVE_LIGHT    1
#define MIE_FFB_18W_CURVE_MEDIUM   3
#define MIE_FFB_18W_CURVE_HIGH     5
#define MIE_FFB_18W_CURVE_ABRUPT   7

#define MIE_FFB_RALLY_LEFT         0x00
#define MIE_FFB_RALLY_RIGHT        0x40
#define MIE_FFB_RALLY_ZERO         MIE_FFB_RALLY_RIGHT
#define MIE_FFB_RALLY_MAX          63
#define MIE_FFB_RALLY_CMD_LAST     (MIE_FFB_RALLY_RIGHT + MIE_FFB_RALLY_MAX)
#define MIE_FFB_RALLY_DIGIT_WEAK   7
#define MIE_FFB_RALLY_DIGIT_SHIFT  12

#define MIE_FFB_M3_INIT_MS         1500
#define MIE_FFB_CMD_M3_RESET       0xCB
#define MIE_FFB_CMD_M3_CLEAR       0xC6
#define MIE_FFB_CMD_M3_INIT        0xC7
#define MIE_FFB_CMD_M3_POWER_MODE  0xC4
#define MIE_FFB_CMD_M3_STOP        0x80
#define MIE_FFB_CMD_M3_IDLE        0x00
#define MIE_FFB_CMD_M3_CENTER      0x08
#define MIE_FFB_CMD_M3_SPRING      0x10
#define MIE_FFB_CMD_M3_FRICTION    0x20
#define MIE_FFB_CMD_M3_VIBRATE     0x30
#define MIE_FFB_CMD_M3_TORQUE_A    0x50
#define MIE_FFB_CMD_M3_TORQUE_B    0x60
#define MIE_FFB_CMD_M3_POWER       0x70
#define MIE_FFB_M3_POWER_FLOOR     50
#define MIE_FFB_M3_POWER_STEP      10
#define MIE_FFB_M3_POWER_LAST      5
#define MIE_FFB_LEVEL7_MAX         7
#define MIE_FFB_LEVEL7_SPAN        6
#define MIE_FFB_GAIN_SPAN          14
#define MIE_FFB_FRICTION_FULL      15

#define MIE_FFB_DAYTONA_RUMBLE_SPAN 14
#define MIE_FFB_DAYTONA_FORCE_MAX  15
#define MIE_FFB_DAYTONA_FORCE_SPAN 14
#define MIE_FFB_DAYTONA_CMD_UNLOCK 0x7E
#define MIE_FFB_DAYTONA_STAT_BOOT  0xCF
#define MIE_FFB_DAYTONA_STAT_WAIT  0xCE
#define MIE_FFB_DAYTONA_STAT_HOME  0xCD
#define MIE_FFB_DAYTONA_STAT_SETTLE 0xCC
#define MIE_FFB_DAYTONA_FAULT_FIRST 0xE0
#define MIE_FFB_DAYTONA_FAULT_LAST 0xE9
#define MIE_FFB_DAYTONA_POLL_MS    20
#define MIE_FFB_DAYTONA_BOOT_MS    5000
#define MIE_FFB_DAYTONA_HOME_MS    3000
#define MIE_FFB_DAYTONA_SETTLE_MS  1000
#define MIE_FFB_DAYTONA_CLEAR_MS   1000

static mie_ffb_fx_t fx = {
    .profile = MIE_FFB_PROFILE_F355,
    .power_pct = MIE_FFB_PCT_100,
    .damper = MIE_FFB_DAMPER_OFF
};

static uint8_t damper_hi = MIE_FFB_DAMPER_HI_INIT;

static bool mie_ffb_daytona_apply_power(void);

static bool mie_ffb_is_f355(mie_ffb_profile_t profile) {
    return profile == MIE_FFB_PROFILE_F355;
}

static bool mie_ffb_is_naomi(mie_ffb_profile_t profile) {
    return mie_ffb_is_f355(profile)
        || profile == MIE_FFB_PROFILE_18WHEELER;
}

static bool mie_ffb_is_rally(mie_ffb_profile_t profile) {
    return profile == MIE_FFB_PROFILE_RALLY2
        || profile == MIE_FFB_PROFILE_NASCAR;
}

static bool mie_ffb_is_daytona(mie_ffb_profile_t profile) {
    return profile == MIE_FFB_PROFILE_DAYTONA2;
}

static uint8_t mie_ffb_snap(uint8_t pct) {
    if(pct > MIE_FFB_POWER_MAX) {
        pct = MIE_FFB_POWER_MAX;
    }

    if(pct < MIE_FFB_F355_SPLIT_60) {
        return MIE_FFB_PCT_60;
    }
    if(pct < MIE_FFB_F355_SPLIT_80) {
        return MIE_FFB_PCT_80;
    }
    if(pct < MIE_FFB_F355_SPLIT_90) {
        return MIE_FFB_PCT_90;
    }
    return MIE_FFB_PCT_100;
}

static uint8_t mie_ffb_power_cmd(uint8_t snapped) {
    if(snapped <= MIE_FFB_PCT_60) {
        return MIE_FFB_CMD_POWER_60;
    }
    if(snapped <= MIE_FFB_PCT_80) {
        return MIE_FFB_CMD_POWER_80;
    }
    if(snapped <= MIE_FFB_PCT_90) {
        return MIE_FFB_CMD_POWER_90;
    }
    return MIE_FFB_CMD_POWER_100;
}

static void mie_ffb_clear_fx(void) {
    fx.active = false;
    fx.test_mode = false;
    fx.spring_gain = 0;
    fx.spring_speed = 0;
    fx.damper = MIE_FFB_DAMPER_OFF;
    fx.rumble = 0;
    fx.torque = 0;
    damper_hi = MIE_FFB_DAMPER_HI_INIT;
}

static void mie_ffb_note_rally(uint8_t cmd) {
    if(cmd == MIE_FFB_CMD_M3_STOP || cmd == MIE_FFB_CMD_M3_RESET) {
        mie_ffb_clear_fx();
        return;
    }
    if(cmd == MIE_FFB_CMD_M3_INIT) {
        fx.active = true;
    }
}

static void mie_ffb_note_model3(uint8_t cmd) {
    if(mie_ffb_is_daytona(fx.profile) && cmd == MIE_FFB_CMD_M3_STOP) {
        return;
    }
    if(cmd == MIE_FFB_CMD_M3_STOP || cmd == MIE_FFB_CMD_M3_RESET) {
        mie_ffb_clear_fx();
        return;
    }
    if(cmd == MIE_FFB_CMD_M3_INIT) {
        fx.active = true;
        return;
    }
    if(cmd >= MIE_FFB_CMD_M3_POWER
            && cmd <= (uint8_t)(MIE_FFB_CMD_M3_POWER + MIE_FFB_M3_POWER_LAST)) {
        fx.power_pct = (uint8_t)(MIE_FFB_M3_POWER_FLOOR
                + (cmd - MIE_FFB_CMD_M3_POWER) * MIE_FFB_M3_POWER_STEP);
    }
}

static uint8_t mie_ffb_level7(uint8_t gain) {
    if(gain == 0) {
        return 0;
    }
    if(gain > MIE_FFB_SPRING_GAIN_MAX) {
        gain = MIE_FFB_SPRING_GAIN_MAX;
    }
    return (uint8_t)(1 + (uint8_t)((gain - 1) * MIE_FFB_LEVEL7_SPAN
            / MIE_FFB_GAIN_SPAN));
}

static uint8_t mie_ffb_model3_power(uint8_t pct) {
    uint8_t step;

    if(pct > MIE_FFB_POWER_MAX) {
        pct = MIE_FFB_POWER_MAX;
    }
    if(pct < MIE_FFB_M3_POWER_FLOOR) {
        return MIE_FFB_CMD_M3_POWER;
    }
    step = (uint8_t)((pct - MIE_FFB_M3_POWER_FLOOR + (MIE_FFB_M3_POWER_STEP / 2))
            / MIE_FFB_M3_POWER_STEP);
    if(step > MIE_FFB_M3_POWER_LAST) {
        step = MIE_FFB_M3_POWER_LAST;
    }
    return (uint8_t)(MIE_FFB_CMD_M3_POWER + step);
}

static uint8_t mie_ffb_spring_cmd(uint8_t gain) {
    return (uint8_t)(MIE_FFB_CMD_M3_CENTER | mie_ffb_level7(gain));
}

static uint8_t mie_ffb_slope_cmd(mie_ffb_spring_t speed) {
    uint8_t slope;

    slope = (uint8_t)speed;
    if(slope > MIE_FFB_SPRING_SPEED_MAX) {
        slope = MIE_FFB_SPRING_SPEED_MAX;
    }
    return (uint8_t)(MIE_FFB_CMD_M3_SPRING | slope);
}

static uint8_t mie_ffb_rumble_cmd(uint8_t level) {
    uint8_t step;

    if(level == 0) {
        return MIE_FFB_CMD_M3_VIBRATE;
    }
    step = (uint8_t)(1 + (uint8_t)((level - 1) * MIE_FFB_DAYTONA_RUMBLE_SPAN
            / MIE_FFB_RUMBLE_SPAN));
    if(step > MIE_FFB_FRICTION_FULL) {
        step = MIE_FFB_FRICTION_FULL;
    }
    return (uint8_t)(MIE_FFB_CMD_M3_VIBRATE | step);
}

static uint8_t mie_ffb_daytona_mag(uint8_t mag) {
    if(mag == 0) {
        return 0;
    }
    if(mag > MIE_FFB_TORQUE_STEP_MAX) {
        mag = MIE_FFB_TORQUE_STEP_MAX;
    }
    mag = (uint8_t)(1 + (uint8_t)((mag - 1) * MIE_FFB_DAYTONA_FORCE_SPAN
            / MIE_FFB_LEVEL7_SPAN));
    if(mag > MIE_FFB_DAYTONA_FORCE_MAX) {
        mag = MIE_FFB_DAYTONA_FORCE_MAX;
    }
    return mag;
}

static uint8_t mie_ffb_const_cmd(int8_t steps) {
    uint8_t mag;
    bool right;

    if(steps > MIE_FFB_TORQUE_STEP_MAX) {
        steps = MIE_FFB_TORQUE_STEP_MAX;
    }
    if(steps < -MIE_FFB_TORQUE_STEP_MAX) {
        steps = -MIE_FFB_TORQUE_STEP_MAX;
    }
    right = steps > 0;
    mag = mie_ffb_daytona_mag((uint8_t)(steps < 0 ? -steps : steps));
    if(mag == 0) {
        return MIE_FFB_CMD_M3_TORQUE_A;
    }
    if(right) {
        return (uint8_t)(MIE_FFB_CMD_M3_TORQUE_A | mag);
    }
    return (uint8_t)(MIE_FFB_CMD_M3_TORQUE_B | mag);
}

static uint8_t mie_ffb_18w_curve(mie_ffb_spring_t speed) {
    switch(speed) {
    case MIE_FFB_SPRING_LIGHT:
        return MIE_FFB_18W_CURVE_LIGHT;
    case MIE_FFB_SPRING_MEDIUM:
        return MIE_FFB_18W_CURVE_MEDIUM;
    case MIE_FFB_SPRING_HIGH:
        return MIE_FFB_18W_CURVE_HIGH;
    default:
        return MIE_FFB_18W_CURVE_ABRUPT;
    }
}

static uint8_t mie_ffb_18w_speed(uint8_t curve) {
    curve = (uint8_t)(curve & MIE_FFB_18W_CURVE_MASK);
    if(curve == MIE_FFB_18W_CURVE_LIGHT) {
        return MIE_FFB_SPRING_LIGHT;
    }
    if(curve == MIE_FFB_18W_CURVE_MEDIUM) {
        return MIE_FFB_SPRING_MEDIUM;
    }
    if(curve == MIE_FFB_18W_CURVE_HIGH) {
        return MIE_FFB_SPRING_HIGH;
    }
    if(curve == MIE_FFB_18W_CURVE_ABRUPT) {
        return MIE_FFB_SPRING_ABRUPT;
    }
    return fx.spring_speed;
}

static bool mie_ffb_note_18w(uint8_t cmd) {
    if(fx.profile != MIE_FFB_PROFILE_18WHEELER) {
        return false;
    }
    if(cmd <= MIE_FFB_CMD_18W_RATE_LAST) {
        return true;
    }
    if(cmd >= MIE_FFB_CMD_18W_GAIN && cmd <= MIE_FFB_CMD_18W_GAIN_LAST) {
        fx.spring_gain = (uint8_t)(cmd & MIE_FFB_NIBBLE_MASK);
        return true;
    }
    if(cmd >= MIE_FFB_CMD_18W_CURVE && cmd <= MIE_FFB_CMD_18W_CURVE_LAST) {
        fx.spring_speed = mie_ffb_18w_speed((uint8_t)(cmd & MIE_FFB_18W_CURVE_MASK));
        return true;
    }
    if((cmd & MIE_FFB_HIGH_NIBBLE) == MIE_FFB_CMD_18W_CENTER_ADD
            || (cmd & MIE_FFB_HIGH_NIBBLE) == MIE_FFB_CMD_18W_CENTER_SUB) {
        return true;
    }
    return false;
}

static void mie_ffb_note(uint8_t cmd) {
    if(mie_ffb_is_rally(fx.profile)) {
        mie_ffb_note_rally(cmd);
        return;
    }
    if(!mie_ffb_is_naomi(fx.profile)) {
        mie_ffb_note_model3(cmd);
        return;
    }

    if(cmd == MIE_FFB_CMD_STOP) {
        fx.active = false;
        fx.test_mode = false;
        fx.spring_gain = 0;
        fx.spring_speed = 0;
        fx.damper = MIE_FFB_DAMPER_OFF;
        fx.rumble = 0;
        fx.torque = 0;
        damper_hi = MIE_FFB_DAMPER_HI_INIT;
        return;
    }

    if(cmd == MIE_FFB_CMD_ENABLE) {
        fx.active = true;
        return;
    }

    if(cmd == MIE_FFB_CMD_TEST) {
        fx.active = false;
        fx.test_mode = true;
        return;
    }

    if(cmd == MIE_FFB_CMD_POWER_100) {
        fx.power_pct = MIE_FFB_PCT_100;
        return;
    }
    if(cmd == MIE_FFB_CMD_POWER_90) {
        fx.power_pct = MIE_FFB_PCT_90;
        return;
    }
    if(cmd == MIE_FFB_CMD_POWER_80) {
        fx.power_pct = MIE_FFB_PCT_80;
        return;
    }
    if(cmd == MIE_FFB_CMD_POWER_60) {
        fx.power_pct = MIE_FFB_PCT_60;
        return;
    }

    if(mie_ffb_note_18w(cmd)) {
        return;
    }

    if(!fx.active) {
        return;
    }

    if(fx.profile != MIE_FFB_PROFILE_18WHEELER
            && cmd >= MIE_FFB_CMD_SPRING && cmd <= MIE_FFB_CMD_SPRING_LAST) {
        fx.spring_gain = (uint8_t)(cmd & MIE_FFB_NIBBLE_MASK);
        fx.spring_speed = (uint8_t)((cmd >> MIE_FFB_SPEED_SHIFT) & MIE_FFB_SPEED_MASK);
        return;
    }

    if(cmd >= MIE_FFB_CMD_RUMBLE && cmd <= MIE_FFB_CMD_RUMBLE_LAST) {
        fx.rumble = (uint8_t)(cmd & MIE_FFB_RUMBLE_MAX);
        fx.rumble_ms = (uint32_t)timer_ms_gettime64();
        return;
    }

    if((cmd & MIE_FFB_HIGH_NIBBLE) == MIE_FFB_CMD_DAMPER_HI) {
        damper_hi = (uint8_t)(cmd & MIE_FFB_NIBBLE_MASK);
        return;
    }

    if((cmd & MIE_FFB_HIGH_NIBBLE) == MIE_FFB_CMD_DAMPER_LO) {
        fx.damper = (uint8_t)((damper_hi << 4) | (cmd & MIE_FFB_NIBBLE_MASK));
        return;
    }

    if(cmd >= MIE_FFB_CMD_TORQUE && cmd <= MIE_FFB_CMD_TORQUE_LAST) {
        if(cmd < MIE_FFB_CMD_TORQUE_POS) {
            fx.torque = (int8_t)((int)MIE_FFB_CMD_TORQUE - (int)cmd);
        }
        else {
            fx.torque = (int8_t)(cmd - MIE_FFB_CMD_TORQUE_POS);
        }
    }
}

bool mie_ffb_set_profile(mie_ffb_profile_t profile) {
    if(profile >= MIE_FFB_PROFILE_COUNT) {
        return false;
    }

    fx.profile = profile;
    return true;
}

const mie_ffb_fx_t *mie_ffb_fx(void) {
    return &fx;
}

static uint32_t mie_ffb_rally_wire(uint8_t cmd) {
    uint8_t step;
    uint8_t packed;

    if(cmd >= MIE_FFB_RALLY_RIGHT) {
        step = (uint8_t)(cmd - MIE_FFB_RALLY_RIGHT);
    }
    else {
        step = (uint8_t)(cmd - MIE_FFB_RALLY_LEFT);
    }
    if(step > MIE_FFB_RALLY_MAX) {
        step = MIE_FFB_RALLY_MAX;
    }
    if(step == 0) {
        return (uint32_t)MIE_FFB_RALLY_DIGIT_WEAK << MIE_FFB_RALLY_DIGIT_SHIFT;
    }

    packed = bit_reverse8((uint8_t)~cmd);
    return ((uint32_t)packed) << MIE_FFB_OUT_SHIFT;
}

bool mie_ffb_command(uint8_t cmd) {
    uint32_t mask;
    uint8_t packed;

    if(mie_ffb_is_rally(fx.profile) && cmd <= MIE_FFB_RALLY_CMD_LAST) {
        mask = mie_ffb_rally_wire(cmd);
    }
    else {
        packed = bit_reverse8((uint8_t)~cmd);
        mask = mie_jvs_get_outputs() & ~MIE_FFB_OUT_MASK;
        mask |= ((uint32_t)packed) << MIE_FFB_OUT_SHIFT;
    }
    if(!mie_jvs_set_outputs(mask, true)) {
        return false;
    }

    fx.cmd = cmd;
    mie_ffb_note(cmd);
    return true;
}

bool mie_ffb_stop(void) {
    if(mie_ffb_is_naomi(fx.profile)) {
        return mie_ffb_command(MIE_FFB_CMD_STOP);
    }
    if(mie_ffb_is_rally(fx.profile)) {
        if(!mie_ffb_command(MIE_FFB_CMD_M3_IDLE)) {
            return false;
        }
        return mie_ffb_command(MIE_FFB_CMD_M3_STOP);
    }
    if(!mie_ffb_command(MIE_FFB_CMD_M3_TORQUE_A)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    if(!mie_ffb_command(MIE_FFB_CMD_M3_VIBRATE)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    if(!mie_ffb_command(MIE_FFB_CMD_M3_FRICTION)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    return mie_ffb_command(MIE_FFB_CMD_M3_SPRING);
}

bool mie_ffb_enable(bool on) {
    if(!on) {
        return mie_ffb_stop();
    }

    if(mie_ffb_is_naomi(fx.profile)) {
        return mie_ffb_command(MIE_FFB_CMD_ENABLE);
    }
    return mie_ffb_command(MIE_FFB_CMD_M3_INIT);
}

static bool mie_ffb_naomi_power(uint8_t cmd) {
    mie_ffb_fx_t saved = fx;

    if(!mie_ffb_stop() || !mie_ffb_command(cmd)
            || !mie_ffb_enable(true)) {
        return false;
    }
    if(!mie_ffb_set_damper(saved.damper)
            || !mie_ffb_set_spring(saved.spring_gain,
                    (mie_ffb_spring_t)saved.spring_speed)) {
        return false;
    }
    return saved.torque == 0 || mie_ffb_set_torque(saved.torque);
}

bool mie_ffb_set_power(uint8_t pct) {
    uint8_t cmd;

    if(mie_ffb_is_rally(fx.profile)) {
        if(pct > MIE_FFB_POWER_MAX) {
            pct = MIE_FFB_POWER_MAX;
        }
        fx.power_pct = pct;
        return true;
    }
    if(mie_ffb_is_daytona(fx.profile)) {
        cmd = mie_ffb_model3_power(pct);
        fx.power_pct = (uint8_t)(MIE_FFB_M3_POWER_FLOOR
                + (cmd - MIE_FFB_CMD_M3_POWER) * MIE_FFB_M3_POWER_STEP);
        if(!fx.active) {
            return true;
        }
        return mie_ffb_daytona_apply_power();
    }

    pct = mie_ffb_snap(pct);
    cmd = mie_ffb_power_cmd(pct);

    if(mie_ffb_is_naomi(fx.profile) && fx.active) {
        if(pct == fx.power_pct) {
            return true;
        }
        return mie_ffb_naomi_power(cmd);
    }

    return mie_ffb_command(cmd);
}

bool mie_ffb_set_spring(uint8_t gain, mie_ffb_spring_t speed) {
    uint8_t cmd;

    if(gain > MIE_FFB_SPRING_GAIN_MAX) {
        gain = MIE_FFB_SPRING_GAIN_MAX;
    }
    if(speed > MIE_FFB_SPRING_SPEED_MAX) {
        speed = MIE_FFB_SPRING_SPEED_MAX;
    }

    if(mie_ffb_is_rally(fx.profile)) {
        return false;
    }
    if(fx.profile == MIE_FFB_PROFILE_18WHEELER) {
        if(!mie_ffb_command((uint8_t)(MIE_FFB_CMD_18W_GAIN | gain))) {
            return false;
        }
        return mie_ffb_command((uint8_t)(MIE_FFB_CMD_18W_CURVE
                | mie_ffb_18w_curve(speed)));
    }
    if(!mie_ffb_is_naomi(fx.profile)) {
        if(!mie_ffb_command(mie_ffb_spring_cmd(gain))) {
            return false;
        }
        thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
        if(!mie_ffb_command(mie_ffb_slope_cmd(speed))) {
            return false;
        }
        fx.spring_gain = gain;
        fx.spring_speed = (uint8_t)speed;
        return true;
    }

    cmd = (uint8_t)(MIE_FFB_CMD_SPRING | (speed << MIE_FFB_SPEED_SHIFT) | gain);
    return mie_ffb_command(cmd);
}

bool mie_ffb_set_damper(uint8_t value) {
    if(mie_ffb_is_rally(fx.profile) || mie_ffb_is_daytona(fx.profile)) {
        return false;
    }
    if(!mie_ffb_command((uint8_t)(MIE_FFB_CMD_DAMPER_HI | (value >> 4)))) {
        return false;
    }

    if(!mie_ffb_command((uint8_t)(MIE_FFB_CMD_DAMPER_LO
            | (value & MIE_FFB_NIBBLE_MASK)))) {
        return false;
    }
    if(fx.profile != MIE_FFB_PROFILE_18WHEELER) {
        return true;
    }
    return mie_ffb_command(MIE_FFB_CMD_18W_CENTER_ADD);
}

bool mie_ffb_set_rumble(uint8_t level) {
    uint8_t cmd;

    if(level > MIE_FFB_RUMBLE_MAX) {
        level = MIE_FFB_RUMBLE_MAX;
    }

    if(mie_ffb_is_rally(fx.profile)) {
        return false;
    }
    if(!mie_ffb_is_naomi(fx.profile)) {
        if(!mie_ffb_command(mie_ffb_rumble_cmd(level))) {
            return false;
        }
        fx.rumble = level;
        fx.rumble_ms = (uint32_t)timer_ms_gettime64();
        return true;
    }

    cmd = (uint8_t)(MIE_FFB_CMD_RUMBLE | level);
    if(mie_ffb_is_f355(fx.profile) && level && fx.cmd == cmd) {
        if(!mie_ffb_command(MIE_FFB_CMD_PING)) {
            return false;
        }
    }
    return mie_ffb_command(cmd);
}

static bool mie_ffb_rally_output(int8_t steps) {
    uint8_t rally;
    uint8_t step;
    uint32_t mask;

    if(steps > MIE_FFB_RALLY_MAX) {
        steps = MIE_FFB_RALLY_MAX;
    }
    if(steps < -MIE_FFB_RALLY_MAX) {
        steps = -MIE_FFB_RALLY_MAX;
    }
    if(steps > 0) {
        step = (uint8_t)steps;
        rally = (uint8_t)(MIE_FFB_RALLY_RIGHT + step);
    }
    else if(steps < 0) {
        step = (uint8_t)(-steps);
        rally = (uint8_t)(MIE_FFB_RALLY_LEFT + step);
    }
    else {
        rally = MIE_FFB_RALLY_ZERO;
    }
    mask = mie_ffb_rally_wire(rally);
    if(!mie_jvs_hold_outputs(mask)) {
        return false;
    }
    fx.cmd = rally;
    mie_ffb_note(rally);
    return true;
}

bool mie_ffb_drive(int8_t steps) {
    if(!mie_ffb_is_rally(fx.profile)) {
        if(fx.profile == MIE_FFB_PROFILE_F355) {
            steps = steps == INT8_MIN ? INT8_MAX : -steps;
        }
        return mie_ffb_set_torque(steps);
    }
    return mie_ffb_rally_output(steps);
}

bool mie_ffb_set_torque(int8_t steps) {
    uint8_t cmd;

    if(mie_ffb_is_rally(fx.profile)) {
        int16_t scaled;

        if(steps > MIE_FFB_TORQUE_STEP_MAX) {
            steps = MIE_FFB_TORQUE_STEP_MAX;
        }
        if(steps < -MIE_FFB_TORQUE_STEP_MAX) {
            steps = -MIE_FFB_TORQUE_STEP_MAX;
        }
        fx.torque = steps;
        scaled = (int16_t)((int32_t)steps * MIE_FFB_RALLY_MAX
                / MIE_FFB_TORQUE_STEP_MAX);
        return mie_ffb_rally_output((int8_t)scaled);
    }

    if(steps > MIE_FFB_TORQUE_STEP_MAX) {
        steps = MIE_FFB_TORQUE_STEP_MAX;
    }
    if(steps < -MIE_FFB_TORQUE_STEP_MAX) {
        steps = -MIE_FFB_TORQUE_STEP_MAX;
    }
    if(!mie_ffb_is_naomi(fx.profile)) {
        if(steps == 0) {
            fx.torque = 0;
            return mie_ffb_set_spring(fx.spring_gain,
                    (mie_ffb_spring_t)fx.spring_speed);
        }
        if(!mie_ffb_command(mie_ffb_const_cmd(steps))) {
            return false;
        }
        fx.torque = steps;
        return true;
    }

    if(steps < 0) {
        cmd = (uint8_t)(MIE_FFB_CMD_TORQUE - steps);
    }
    else {
        cmd = (uint8_t)(MIE_FFB_CMD_TORQUE_POS + steps);
    }

    return mie_ffb_command(cmd);
}

static mie_drv_state_t *mie_ffb_drv(void) {
    maple_device_t *dev;

    dev = maple_enum_type(0, MAPLE_FUNC_MIE);
    if(!dev || !dev->status) {
        return NULL;
    }
    return (mie_drv_state_t *)dev->status;
}

static bool mie_ffb_players(uint16_t *p1, uint16_t *p2) {
    mie_drv_state_t *st;

    st = mie_ffb_drv();
    if(!st) {
        return false;
    }

    *p1 = st->jvs.p1.raw;
    *p2 = st->jvs.p2.raw;
    return true;
}

static bool mie_ffb_sampled(void) {
    mie_drv_state_t *st;

    st = mie_ffb_drv();
    return st && st->input_baseline;
}

uint8_t mie_ffb_reply(void) {
    uint16_t p1;
    uint16_t p2;
    uint8_t wire;

    if(!mie_ffb_players(&p1, &p2)) {
        return fx.reply;
    }

    wire = (uint8_t)(((~p1) & MIE_FFB_STATUS_MASK)
            | (((~p2) & MIE_FFB_STATUS_MASK) >> 4));
    fx.reply = bit_reverse8(wire);
    return fx.reply;
}

static bool mie_ffb_confirm_run(void) {
    if(!mie_ffb_stop()) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    if(!mie_ffb_command(MIE_FFB_CMD_PING)) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    return mie_ffb_sampled() && mie_ffb_reply() == MIE_FFB_FLAG_STOP;
}

static bool mie_ffb_wait_home(void) {
    uint32_t start;
    uint32_t ready_at;
    uint32_t now;
    uint8_t reply;

    reply = 0;
    ready_at = 0;
    start = (uint32_t)timer_ms_gettime64();
    do {
        if(!mie_ffb_command(MIE_FFB_CMD_PING)) {
            thd_sleep(MIE_FFB_SETTLE_MS);
            continue;
        }
        thd_sleep(MIE_FFB_SETTLE_MS);
        now = (uint32_t)timer_ms_gettime64();
        if(mie_ffb_sampled()) {
            reply = mie_ffb_reply();
            if(reply == MIE_FFB_FLAG_RUN && mie_ffb_confirm_run()) {
                reply = MIE_FFB_FLAG_STOP;
            }
            if(reply == MIE_FFB_FLAG_STOP) {
                if(ready_at == 0) {
                    ready_at = now;
                }
                else if(now - ready_at >= MIE_FFB_HOME_STABLE_MS) {
                    return true;
                }
            }
            else {
                ready_at = 0;
            }
        }
        thd_sleep(MIE_FFB_SETTLE_MS);
    } while((uint32_t)timer_ms_gettime64() - start < MIE_FFB_HOME_MS);

    dbglog(DBG_ERROR, "mie: ffb still positioning %02x\n", reply);
    return false;
}

static bool mie_ffb_ping_ready(void) {
    uint32_t start;
    uint8_t reply;

    reply = 0;
    start = (uint32_t)timer_ms_gettime64();
    do {
        if(!mie_ffb_command(MIE_FFB_CMD_PING)) {
            return false;
        }
        thd_sleep(MIE_FFB_SETTLE_MS);
        if(mie_ffb_sampled()) {
            reply = mie_ffb_reply();
            if(reply == MIE_FFB_PING_ACK) {
                fx.board_present = true;
                return true;
            }
        }
    } while((uint32_t)timer_ms_gettime64() - start < MIE_FFB_PING_WAIT_MS);

    dbglog(DBG_ERROR, "mie: ffb ping reply %02x\n", reply);
    return false;
}

static bool mie_ffb_naomi_running(void) {
    if(!mie_ffb_command(MIE_FFB_CMD_PING)) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    if(mie_ffb_sampled() && mie_ffb_reply() == MIE_FFB_FLAG_RUN) {
        return true;
    }
    dbglog(DBG_ERROR, "mie: ffb enable reply %02x\n", mie_ffb_reply());
    return false;
}

static bool mie_ffb_naomi_bringup(uint8_t power_pct) {
    if(!mie_ffb_wait_home() || !mie_ffb_stop()) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    if(!mie_ffb_set_power(power_pct)) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    if(!mie_ffb_ping_ready() || !mie_ffb_enable(true)) {
        return false;
    }
    thd_sleep(MIE_FFB_SETTLE_MS);
    if(!mie_ffb_naomi_running()) {
        return false;
    }
    fx.board_present = true;
    return true;
}

static bool mie_ffb_daytona_fault(uint8_t reply) {
    return reply >= MIE_FFB_DAYTONA_FAULT_FIRST
        && reply <= MIE_FFB_DAYTONA_FAULT_LAST;
}

static bool mie_ffb_daytona_busy(uint8_t reply) {
    return reply == 0
        || reply == MIE_FFB_DAYTONA_STAT_BOOT
        || reply == MIE_FFB_DAYTONA_STAT_WAIT
        || reply == MIE_FFB_DAYTONA_STAT_HOME
        || reply == MIE_FFB_DAYTONA_STAT_SETTLE;
}

static bool mie_ffb_daytona_reached(uint8_t want, uint8_t reply) {
    if(!mie_ffb_daytona_busy(reply)) {
        return true;
    }
    if(want == MIE_FFB_DAYTONA_STAT_HOME) {
        return reply == MIE_FFB_DAYTONA_STAT_HOME
            || reply == MIE_FFB_DAYTONA_STAT_SETTLE;
    }
    if(want == MIE_FFB_DAYTONA_STAT_SETTLE) {
        return reply == MIE_FFB_DAYTONA_STAT_SETTLE;
    }
    return false;
}

static int mie_ffb_daytona_poll(uint8_t want, uint32_t limit_ms) {
    uint32_t start;
    uint8_t reply;

    start = (uint32_t)timer_ms_gettime64();
    for(;;) {
        reply = mie_ffb_reply();
        if(mie_ffb_daytona_fault(reply)) {
            dbglog(DBG_ERROR, "mie: daytona fault %02x\n", reply);
            return -1;
        }
        if(mie_ffb_daytona_reached(want, reply)) {
            return 1;
        }
        if((uint32_t)timer_ms_gettime64() - start >= limit_ms) {
            dbglog(DBG_INFO, "mie: daytona wait %02x reply %02x\n", want, reply);
            return 0;
        }
        thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    }
}

static bool mie_ffb_daytona_apply_power(void) {
    uint8_t cmd;
    mie_ffb_fx_t saved = fx;

    cmd = mie_ffb_model3_power(saved.power_pct);
    if(!mie_ffb_command(MIE_FFB_CMD_M3_POWER_MODE)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    if(!mie_ffb_command(cmd)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    if(!mie_ffb_command(MIE_FFB_CMD_M3_CLEAR)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_CLEAR_MS);
    if(!mie_ffb_command(MIE_FFB_CMD_M3_INIT)) {
        return false;
    }
    thd_sleep(MIE_FFB_DAYTONA_POLL_MS);
    if(saved.spring_gain != 0
            && !mie_ffb_set_spring(saved.spring_gain,
                    (mie_ffb_spring_t)saved.spring_speed)) {
        return false;
    }
    return saved.torque == 0 || mie_ffb_set_torque(saved.torque);
}

static bool mie_ffb_daytona_start(uint8_t power_pct) {
    uint8_t reply;
    int stage;

    reply = mie_ffb_reply();
    if(mie_ffb_daytona_fault(reply)) {
        dbglog(DBG_ERROR, "mie: daytona fault %02x\n", reply);
        return false;
    }
    if(mie_ffb_daytona_busy(reply)) {
        if(!mie_ffb_command(MIE_FFB_DAYTONA_CMD_UNLOCK)) {
            return false;
        }
        stage = mie_ffb_daytona_poll(MIE_FFB_DAYTONA_STAT_HOME,
                MIE_FFB_DAYTONA_BOOT_MS);
        if(stage <= 0) {
            return false;
        }
        reply = mie_ffb_reply();
        if(mie_ffb_daytona_busy(reply)) {
            if(!mie_ffb_command(MIE_FFB_CMD_M3_STOP)) {
                return false;
            }
            stage = mie_ffb_daytona_poll(MIE_FFB_DAYTONA_STAT_SETTLE,
                    MIE_FFB_DAYTONA_HOME_MS);
            if(stage <= 0) {
                return false;
            }
            stage = mie_ffb_daytona_poll(0, MIE_FFB_DAYTONA_SETTLE_MS);
            if(stage <= 0) {
                return false;
            }
        }
    }
    fx.power_pct = power_pct;
    if(!mie_ffb_daytona_apply_power()) {
        return false;
    }
    fx.active = true;
    fx.board_present = true;
    return true;
}

bool mie_ffb_start(uint8_t power_pct) {
    uint32_t start;

    fx.board_present = false;
    if(mie_ffb_is_rally(fx.profile)) {
        if(!mie_ffb_command(MIE_FFB_CMD_M3_RESET)) {
            return false;
        }
        if(!mie_ffb_command(MIE_FFB_CMD_M3_CLEAR)) {
            return false;
        }
        if(!mie_ffb_command(MIE_FFB_CMD_M3_INIT)) {
            return false;
        }
        thd_sleep(MIE_FFB_M3_INIT_MS);
        if(!mie_ffb_set_power(power_pct)) {
            return false;
        }
        fx.active = true;
        fx.board_present = true;
        return true;
    }

    if(mie_ffb_is_daytona(fx.profile)) {
        return mie_ffb_daytona_start(power_pct);
    }

    start = (uint32_t)timer_ms_gettime64();
    do {
        if(mie_ffb_naomi_bringup(power_pct)) {
            return true;
        }
        thd_sleep(MIE_FFB_SETTLE_MS);
    } while((uint32_t)timer_ms_gettime64() - start < MIE_FFB_START_MS);

    return false;
}

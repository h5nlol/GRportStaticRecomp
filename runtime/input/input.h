/* input.h — public knobs of the input layer (runtime/input). Owner: media/input agent.
 * The guest-facing side is only rt_exports_input[]; everything here is for the host app / UI / tests. */
#ifndef GR_INPUT_H
#define GR_INPUT_H
#ifdef __cplusplus
extern "C" {
#endif

/* ---- rear touch emulation ----
 * Phones have no back panel. Rectangles (normalised screen coords 0..1, origin top-left) in which a
 * front-panel touch that *starts* inside is turned into a rear-panel touch (and hidden from the front panel).
 * Position inside the rectangle is mapped to the full rear panel. Max 4 regions. Default: none.
 * Env GR_REAR_REGIONS="x0,y0,x1,y1;x0,y0,x1,y1" (read once at first use). */
/* 1 while Kat is in the float / gravity-aim state (PlayerActionFloat is being updated; 200 ms hold-off). Thread safe. */
int input_player_floating(void);
void inp_set_rear_regions(const float (*rects)[4], int count);

#define GR_INPUT_HAS_MOTION_EXT 1

/* ---- motion knobs (env defaults in brackets) ----
 * gyro sensitivity multiplier [GR_GYRO_SENS=1.0], per-axis invert mask bit0=x bit1=y bit2=z [GR_GYRO_INVERT=0],
 * accel sign applied to PlatInput.accel before it is turned into Vita convention [GR_ACCEL_SIGN=1, see PLATFORM_NEEDS.md],
 * quaternion convention 1 = Vita identity-at-reset (flat = 0,0,0,+1), 0 = legacy 180-deg offset [GR_MOTION_QUAT_MODE=1],
 * gyro unit scale applied to the reported angularVelocity [GR_GYRO_UNIT=1.0]. */
void inp_set_gyro_sensitivity(float s);
void inp_set_gyro_invert(int mask);
void inp_set_accel_sign(float s);
void inp_set_quat_mode(int mode);
void inp_set_gyro_unit(float s);
/* Re-measure the gyro bias: keep the device still for ~1 s after calling. */
void inp_calibrate_gyro(void);
/* Recenter yaw (or full orientation if tilt correction is off) on the next motion update. */
void inp_recenter_motion(void);

/* ---- helpers for platform glue: Android sensor frame -> PlatInput convention ----
 * android_accel in m/s^2 (TYPE_ACCELEROMETER, includes gravity), android_gyro in rad/s (TYPE_GYROSCOPE),
 * both in the device's natural (portrait) frame. display_rotation = Surface.ROTATION_x (0,1,2,3).
 * Output: PlatInput convention = screen axes (x right, y up, z towards viewer), accel in g with flat face-up = (0,0,+1),
 * gyro in rad/s, right-handed. */
void inp_android_to_screen(const float android_accel[3], const float android_gyro[3], int display_rotation,
                           float out_accel_g[3], float out_gyro[3]);
/* Android TYPE_GAME_ROTATION_VECTOR {x,y,z,w} (natural device -> world) -> screen->world {x,y,z,w} = q_0 * q_z(-alpha). */
void inp_android_quat_to_screen(const float android_quat[4], int display_rotation, float out_quat[4]);

/* ---- host/test side ---- */
/* Test hook: when set, replaces plat_get_input() (so tests need no platform). */
struct PlatInput;
typedef void (*InpSourceFn)(struct PlatInput *out);
void inp_set_test_source(InpSourceFn fn);

#ifdef __cplusplus
}
#endif
#endif

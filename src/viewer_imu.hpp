#pragma once

#include "expr_eval.hpp"

#include <cstdint>
#include <vector>

namespace pollux {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Vec3Q14 {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
};

struct ImuReadout {
    const char* key;
    const char* label;
    const char* unit;
    double value;
};

// Orthographic camera basis derived from gravity (angle_x, angle_y) and windowed gyro-Z (angle_z).
// World convention matches Blender: +X right, +Y depth, +Z up.
// Camera basis: u = screen right, v = screen up, w = toward camera (depth).
struct OrthoBasis {
    static constexpr int kQ14Shift = 14;
    static constexpr int32_t kQ14One = 1 << kQ14Shift; // 16384

    Vec3f u{1.0f, 0.0f, 0.0f};
    Vec3f v{0.0f, 0.0f, 1.0f};
    Vec3f w{0.0f, -1.0f, 0.0f};

    Vec3Q14 u_q14{kQ14One, 0, 0};
    Vec3Q14 v_q14{0, 0, kQ14One};
    Vec3Q14 w_q14{0, -kQ14One, 0};

    // Project world point P into screen-centered offset (px, py) and camera depth (larger = closer)
    inline void project_float(float x, float y, float z, float scale,
                              float cx, float cy,
                              float& out_sx, float& out_sy, float& out_depth) const {
        float rx = x * u.x + y * u.y + z * u.z;
        float ry = x * v.x + y * v.y + z * v.z;
        float rz = x * w.x + y * w.y + z * w.z;
        out_sx = cx + rx * scale;
        out_sy = cy - ry * scale;
        out_depth = rz;
    }

    // Q14 fixed-point projection: input world coordinates in Q8 (val * 256), scale in Q8 (scale * 256).
    // Returns Q16.16 screen coordinates and Q14 depth.
    inline void project_fixed_q14(int32_t x_q8, int32_t y_q8, int32_t z_q8,
                                  int32_t scale_q8,
                                  int32_t cx_q16, int32_t cy_q16,
                                  int32_t& out_sx_q16, int32_t& out_sy_q16, int32_t& out_depth_q14) const {
        int64_t rx_q22 = static_cast<int64_t>(x_q8) * u_q14.x +
                         static_cast<int64_t>(y_q8) * u_q14.y +
                         static_cast<int64_t>(z_q8) * u_q14.z;
        int64_t ry_q22 = static_cast<int64_t>(x_q8) * v_q14.x +
                         static_cast<int64_t>(y_q8) * v_q14.y +
                         static_cast<int64_t>(z_q8) * v_q14.z;
        int64_t rz_q22 = static_cast<int64_t>(x_q8) * w_q14.x +
                         static_cast<int64_t>(y_q8) * w_q14.y +
                         static_cast<int64_t>(z_q8) * w_q14.z;

        // rx_q22 >> 14 => Q8; * scale_q8 => Q16
        int64_t rx_q8 = rx_q22 >> 14;
        int64_t ry_q8 = ry_q22 >> 14;
        out_sx_q16 = cx_q16 + static_cast<int32_t>(rx_q8 * scale_q8);
        out_sy_q16 = cy_q16 - static_cast<int32_t>(ry_q8 * scale_q8);
        out_depth_q14 = static_cast<int32_t>(rz_q22 >> 8);
    }
};

class ViewerImu {
public:
    static constexpr double kDefaultPitch = 28.0;
    static constexpr double kDefaultYaw = 45.0;

    // Gravity-derived camera angles (degrees)
    double angle_x = kDefaultPitch; // Pitch derived from gravity (atan2)
    double angle_y = 0.0;           // Roll derived from gravity (atan2)

    // Windowed gyro-Z angle: initialized to 45 deg + windowed gyro displacement
    double angle_z = kDefaultYaw;
    double yaw_offset = 0.0;        // Displacement around 45 deg

    // Magnetic encoder (deg)
    double encoder = 0.0;

    // Simulated IMU raw sensors
    double ax = 0.0, ay = 0.0, az = 1.0; // g (gravity + shake)
    double gx = 0.0, gy = 0.0, gz = 0.0; // deg/s
    double shake = 0.0;

    // Control flags
    bool auto_sway = false;
    bool spring_return = false;
    bool yaw_auto_center = true; // Windowed gyro-Z slowly returns toward 45 deg
    double yaw_decay_rate = 1.35; // 1/s decay rate when yaw_auto_center is true

    void reset(double default_pitch = kDefaultPitch, double default_yaw = kDefaultYaw);
    void trigger_shake(double strength = 1.0);
    void apply_drag(double dx, double dy, bool adjust_yaw);
    void step(double dt_sec, double elapsed_ms);

    // Compute orthographic projection basis (both float and Q14 fixed-point)
    OrthoBasis compute_ortho_basis() const;

    // 3D rotation for rendering the interactive Pollux IMU gizmo
    Vec3 rotate_vec(const Vec3& v) const;

    void fill_vars(ExprVars& vars, double elapsed_ms) const;
    std::vector<ImuReadout> list_readouts(double elapsed_ms) const;

private:
    double base_pitch_ = kDefaultPitch;
    double base_yaw_ = kDefaultYaw;

    // Internal tilt angles driving simulated gravity vector
    double tilt_x_ = kDefaultPitch;
    double tilt_y_ = 0.0;
    double pending_yaw_input_ = 0.0;

    double prev_tilt_x_ = kDefaultPitch;
    double prev_tilt_y_ = 0.0;
    double prev_yaw_offset_ = 0.0;
    double shake_phase_ = 0.0;
};

} // namespace pollux

#include "viewer_imu.hpp"

#include <algorithm>
#include <cmath>

namespace pollux {

namespace {
constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
constexpr double kRad2Deg = 180.0 / 3.14159265358979323846;

inline int32_t to_q14(double v) {
    return static_cast<int32_t>(std::lround(v * static_cast<double>(OrthoBasis::kQ14One)));
}
} // namespace

void ViewerImu::reset(double default_pitch, double default_yaw) {
    base_pitch_ = default_pitch;
    base_yaw_ = default_yaw;
    tilt_x_ = default_pitch;
    tilt_y_ = 0.0;
    angle_x = default_pitch;
    angle_y = 0.0;
    yaw_offset = 0.0;
    angle_z = default_yaw;
    pending_yaw_input_ = 0.0;
    encoder = 0.0;
    gx = gy = gz = 0.0;
    shake = 0.0;
    auto_sway = false;
    prev_tilt_x_ = tilt_x_;
    prev_tilt_y_ = tilt_y_;
    prev_yaw_offset_ = 0.0;

    const double p = tilt_x_ * kDeg2Rad;
    ax = 0.0;
    ay = std::sin(p);
    az = std::cos(p);
}

void ViewerImu::trigger_shake(double strength) {
    shake = std::min(2.0, shake + strength);
}

void ViewerImu::apply_drag(double dx, double dy, bool adjust_yaw) {
    if (adjust_yaw) {
        pending_yaw_input_ += dx * 0.65;
    } else {
        tilt_y_ = std::clamp(tilt_y_ + dx * 0.55, -85.0, 85.0);
        tilt_x_ = std::clamp(tilt_x_ + dy * 0.55, -85.0, 85.0);
    }

    double speed = std::hypot(dx, dy);
    if (speed > 12.0) {
        shake = std::min(2.0, shake + (speed - 12.0) * 0.015);
    }
}

void ViewerImu::step(double dt_sec, double elapsed_ms) {
    if (dt_sec <= 0.0) dt_sec = 1.0 / 60.0;
    if (dt_sec > 0.1) dt_sec = 0.1;

    if (auto_sway) {
        double t = elapsed_ms * 0.001;
        tilt_x_ = base_pitch_ + 16.0 * std::sin(t * 0.85);
        tilt_y_ = 24.0 * std::sin(t * 1.15);
        yaw_offset = 22.0 * std::sin(t * 0.52);
        pending_yaw_input_ = 0.0;
    } else {
        if (spring_return) {
            double damp = std::exp(-4.0 * dt_sec);
            tilt_x_ = base_pitch_ + (tilt_x_ - base_pitch_) * damp;
            tilt_y_ *= damp;
        }

        // Windowed gyro-Z integration: integrate user gyro delta and slowly decay toward 0 (center=45 deg)
        if (std::fabs(pending_yaw_input_) > 1e-6) {
            yaw_offset += pending_yaw_input_;
            pending_yaw_input_ = 0.0;
        } else if (yaw_auto_center) {
            yaw_offset *= std::exp(-yaw_decay_rate * dt_sec);
            if (std::fabs(yaw_offset) < 0.01) yaw_offset = 0.0;
        }
        yaw_offset = std::clamp(yaw_offset, -180.0, 180.0);
    }

    angle_z = base_yaw_ + yaw_offset;

    // Angular velocity (deg/s)
    double inst_gx = (tilt_x_ - prev_tilt_x_) / dt_sec;
    double inst_gy = (tilt_y_ - prev_tilt_y_) / dt_sec;
    double inst_gz = (yaw_offset - prev_yaw_offset_) / dt_sec;
    gx = gx * 0.65 + inst_gx * 0.35;
    gy = gy * 0.65 + inst_gy * 0.35;
    gz = gz * 0.65 + inst_gz * 0.35;

    prev_tilt_x_ = tilt_x_;
    prev_tilt_y_ = tilt_y_;
    prev_yaw_offset_ = yaw_offset;

    // Decay shake energy
    shake *= std::exp(-2.8 * dt_sec);
    if (shake < 0.001) shake = 0.0;
    shake_phase_ += dt_sec * 34.0;

    // Gravity vector on device axes (pure gravity + dynamic shake)
    const double p = tilt_x_ * kDeg2Rad;
    const double r = tilt_y_ * kDeg2Rad;
    const double grav_x = std::sin(r) * std::cos(p);
    const double grav_y = std::sin(p);
    const double grav_z = std::cos(r) * std::cos(p);

    // Derive angle_x / angle_y directly from gravity direction (atan2)
    angle_x = std::atan2(grav_y, std::hypot(grav_x, grav_z)) * kRad2Deg;
    angle_y = std::atan2(grav_x, grav_z) * kRad2Deg;

    double shake_x = shake * 0.85 * std::sin(shake_phase_);
    double shake_y = shake * 0.65 * std::cos(shake_phase_ * 1.37);
    double shake_z = shake * 0.40 * std::sin(shake_phase_ * 0.83);

    ax = grav_x + shake_x;
    ay = grav_y + shake_y;
    az = grav_z + shake_z;
}

OrthoBasis ViewerImu::compute_ortho_basis() const {
    const double y = angle_z * kDeg2Rad;
    const double p = angle_x * kDeg2Rad;
    const double r = angle_y * kDeg2Rad;

    const double cy = std::cos(y), sy = std::sin(y);
    const double cp = std::cos(p), sp = std::sin(p);
    const double cr = std::cos(r), sr = std::sin(r);

    // Step 1: Rotate around world +Z (up) by yaw = angle_z
    // At yaw = 0: u0 = (+1, 0, 0), v0 = (0, 0, +1), w0 = (0, -1, 0) (looking toward +Y)
    const Vec3 u0{cy, sy, 0.0};
    const Vec3 v0{0.0, 0.0, 1.0};
    const Vec3 w0{sy, -cy, 0.0};

    // Step 2: Pitch around u0 by angle_x (positive pitch tilts camera up to look down onto +Z top face)
    const Vec3 u1 = u0;
    const Vec3 v1{
        v0.x * cp - w0.x * sp,
        v0.y * cp - w0.y * sp,
        v0.z * cp - w0.z * sp
    };
    const Vec3 w1{
        w0.x * cp + v0.x * sp,
        w0.y * cp + v0.y * sp,
        w0.z * cp + v0.z * sp
    };

    // Step 3: Roll around w1 by angle_y
    const Vec3 u{
        u1.x * cr - v1.x * sr,
        u1.y * cr - v1.y * sr,
        u1.z * cr - v1.z * sr
    };
    const Vec3 v{
        u1.x * sr + v1.x * cr,
        u1.y * sr + v1.y * cr,
        u1.z * sr + v1.z * cr
    };
    const Vec3 w = w1;

    OrthoBasis b;
    b.u = {static_cast<float>(u.x), static_cast<float>(u.y), static_cast<float>(u.z)};
    b.v = {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
    b.w = {static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)};

    b.u_q14 = {to_q14(u.x), to_q14(u.y), to_q14(u.z)};
    b.v_q14 = {to_q14(v.x), to_q14(v.y), to_q14(v.z)};
    b.w_q14 = {to_q14(w.x), to_q14(w.y), to_q14(w.z)};
    return b;
}

Vec3 ViewerImu::rotate_vec(const Vec3& v) const {
    const double p = (angle_x - base_pitch_) * kDeg2Rad;
    const double r = angle_y * kDeg2Rad;
    const double y = yaw_offset * kDeg2Rad;

    double cz = std::cos(y), sz = std::sin(y);
    double x1 = v.x * cz - v.y * sz;
    double y1 = v.x * sz + v.y * cz;
    double z1 = v.z;

    double cy = std::cos(r), sy = std::sin(r);
    double x2 = x1 * cy + z1 * sy;
    double y2 = y1;
    double z2 = -x1 * sy + z1 * cy;

    double cx = std::cos(p), sx = std::sin(p);
    double x3 = x2;
    double y3 = y2 * cx - z2 * sx;
    double z3 = y2 * sx + z2 * cx;

    return {x3, y3, z3};
}

void ViewerImu::fill_vars(ExprVars& vars, double elapsed_ms) const {
    vars["time"] = elapsed_ms;
    vars["time_s"] = elapsed_ms * 0.001;
    vars["angle_x"] = angle_x;
    vars["angle_y"] = angle_y;
    vars["angle_z"] = angle_z;
    vars["yaw_offset"] = yaw_offset;
    vars["pitch"] = angle_x;
    vars["roll"] = angle_y;
    vars["yaw"] = angle_z;
    vars["ax"] = ax;
    vars["ay"] = ay;
    vars["az"] = az;
    vars["gx"] = gx;
    vars["gy"] = gy;
    vars["gz"] = gz;
    vars["shake"] = shake;
    vars["encoder"] = encoder;
}

std::vector<ImuReadout> ViewerImu::list_readouts(double elapsed_ms) const {
    return {
        {"angle_x",    "重力俯仰 X",    "deg",   angle_x},
        {"angle_y",    "重力横滚 Y",    "deg",   angle_y},
        {"angle_z",    "偏航 Z (45°+Δ)", "deg",   angle_z},
        {"yaw_offset", "陀螺仪窗口 ΔZ",  "deg",   yaw_offset},
        {"ax",         "重力分量 X",    "g",     ax},
        {"ay",         "重力分量 Y",    "g",     ay},
        {"az",         "重力分量 Z",    "g",     az},
        {"gz",         "陀螺仪 Z",      "deg/s", gz},
        {"shake",      "摇晃能量",      "",      shake},
        {"encoder",    "磁编码器",      "deg",   encoder},
        {"time_s",     "时间",          "s",     elapsed_ms * 0.001},
    };
}

} // namespace pollux

# Pollux 混合渲染查看器 (Pollux Bonsai Viewer)

面向 **微雪 ESP32-S3-Touch-AMOLED-1.43C (466×466 圆屏)** 的 **A+B 混合 3D 盆景纯查看器**，用于验证从 Blender 导出的轻量场景数据在 ESP32-S3 端侧的渲染效果与性能指标。

## 核心架构特性

1. **正交定点投影 + 重力/陀螺仪混合姿态 (`ViewerImu`)**
   - 世界坐标采用 Blender 约定（`+X` 右、`+Y` 纵深、`+Z` 朝上）。
   - `angle_x` / `angle_y` 由模拟重力加速度矢量 `(ax, ay, az)` 通过 `atan2` 反推。
   - `angle_z` 初始化为 `45°`（经典等轴测三面视角），叠加**陀螺仪 Z 轴窗口积分位移 `yaw_offset`**，并支持平滑回正到 `45°`。
   - 支持 **Q14 定点正交矩阵** 与浮点参考实时切换对照。

2. **两阶段 RGB565 混合渲染管线 (`116×116 -> 466×466`)**
   - **Phase 1 (116×116 快速填充)**：全场景图元在 `116×116` RGB565 缓冲中快速光栅化，然后 **4× 邻近放大**到 `466×466`（模拟 ESP32-S3 SIMD 放大加速）。
   - **Phase 2 (466×466 细节补全)**：仅对标记 `detail_pass: true` 的高精 UV 纹理面、多边形 1px 轮廓边 (`draw_border: true`)、以及 1-bit 掩码的 1px 外轮廓像素进行补全写屏。
   - 顶栏可随时切换 **混合 116+细节 / 仅 116 填充 / 原生 466** 三种模式，以及 **`查表剔除`**（开启后优先使用 `view_table` 离线预计算背面剔除与深度预排序，带 `0.35°` 格子切换滞回，超出范围自动回退运行时剔除）。

3. **A+B 混合图元支持**
   - **`convex_poly`**：任意凸多边形顶点集，支持逐顶点公式表达式（`${angle_x}`, `${angle_y}`, `${angle_z}`, `${time_s}`, `${shake}` 等）、背面剔除、漫反射着色、仿射 UV 纹理映射（Q16.16 步进）与 UV 变换 (`scale/offset/rot`)。
   - **`bitmask_1bit`**：每像素 1 字节打包 **8 层 1-bit 位平面**，支持三种模式：
     - `anim`：8 帧时间循环动图；
     - `multiview`：按 `angle_z` / `angle_x` / `angle_y` 切换 8 视角轮廓（支持抖动插值 `dither_interp`）；
     - `volume`：沿 `slice_step` 3D 堆叠 8 层切片实现立体体积感。
   - **`ellipse`**：3D 锚点投影椭圆（投影/底座）。

4. **YAML 热重载与调试视图**
   - 开启顶栏 `热重载` 后，修改 `scenes/*.yaml` 文件将在 300ms 内自动刷新画面（也支持 `F5` 手动重载），便于配合 Blender 导出插件实时预览。
   - 左侧提供调试视图切换：`无` / `线框` / `细节像素`（高亮 Phase 2 写屏像素）/ `Overdraw`（热力图）/ `UV棋盘`。

## 编译与运行（Bash）

```bash
cd tools/bonsai_viewer
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build -j
./build/pollux_bonsai_viewer.exe
```

CMake 会将 SDL、yaml-cpp 和 MinGW C++ runtime DLL 复制到 `build/`，可直接从该目录运行。

运行无头自动化自检（校验旧 demo 加载与三种管线、投影精度和 1-bit 模式，并验证 VolumePair pitch 混合与 PostProcLayer Screen/IMU 形变实际改变 framebuffer；日志输出至 `build/self_test_log.txt`）：

```bash
./build/pollux_bonsai_viewer.exe --self-test
```

## YAML 场景格式（供 Blender 导出插件对接）

参考 [scenes/demo_hybrid_bonsai.yaml](scenes/demo_hybrid_bonsai.yaml)：
- `textures`: 支持内建过程纹理 (`ceramic` / `soil` / `bark` / `moss` / `wood` / `water` / `checker`) 或外部 24 位无压缩 `.bmp` / P6 `.ppm` (`file: ...`)。
- `primitives`:
  - `type: convex_poly`: 包含 `vertices: [{x, y, z, u, v, x_expr?, y_expr?, z_expr?}]`、`normal`（可选，不填则自动计算）、`backface_cull`、`texture`、`uv_transform`、`draw_border`、`detail_pass`。
  - `type: bitmask_1bit`: 包含 `mode: anim | multiview | volume`、`w`、`h`、`bitplanes_hex`（或 `generator`）、`scale`、`slice_step` / `slice_colors` / `view_axis` / `fps`、`detail_pass`。
  - `type: ellipse`: 包含 `x, y, z, rx, ry, color, draw_border`。

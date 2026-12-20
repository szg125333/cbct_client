# CBCT Client

基于 **Qt5 + VTK9 + GDCM/DCMTK** 的医学 CBCT 采集与影像查看桌面客户端，面向 Linux x86_64。

主要能力：

- **模拟采集**：按配方驱动 PLC（Modbus TCP）旋转龙门架，模拟平板读取 `.his` 投影序列，实时完成显示、在线分析、落盘与检测记录入库。
- **三视图查看**：DICOM 序列加载、轴状/矢状/冠状三视图联动、图像平移/缩放/探测、切片滚动、窗宽窗位预设、CT/CBCT 图像叠加混合、RTSTRUCT 轮廓叠加与显隐。
- **测量与统计**：长度、角度、矩形 ROI、手绘 ROI，一键导出 CSV（测量记录 + ROI 统计）。
- **3D 可视化**：体绘制（骨窗/软组织预设）、旋转/平移/缩放交互。
- **OIS 对接**：连接 OIS 服务查询检查列表并下载 DICOM 序列。

---

## 整体架构

```
┌──────────────────────────────────────────────────────────────────────┐
│  app（可执行程序 cbct_client，Qt Widgets + VTK）                       │
│                                                                      │
│  MainWindow / LeftPanel / MainToolbar                                │
│  ├── AcquisitionPanel      配方选择、开始采集、检测记录               │
│  ├── AcquisitionImagePanel 2D 投影实时显示、进度条                    │
│  ├── ThreeViewPanel        三视图（引擎见 ui/view/engine/）           │
│  ├── Volume3dPanel         3D 体绘制                                  │
│  └── bridge/               app ↔ core 适配层                          │
│       ScanBridge / DetectorBridge / DicomBridge / OisBridge /         │
│       RecipeBridge / RecordBridge                                    │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ 调用 / 信号槽
┌───────────────────────────────▼──────────────────────────────────────┐
│  core（动态库 libcbct_core.so，不依赖 Qt Widgets / VTK）               │
│                                                                      │
│  ClientCore（单例门面）                                               │
│  ├── recipe/      配方模型与管理（RecipeManager / recipes.json）       │
│  ├── device/                                                         │
│  │   ├── plc/         Modbus TCP 传输、寄存器契约、PlcClient 状态机    │
│  │   ├── scan/        ScanSequencer 扫描编排、投影角度表               │
│  │   ├── detector_simulator + his_projection_sequence  模拟平板       │
│  │   ├── image/       BufferPool、ImageDispatcher、ProjectionWriter   │
│  │   └── analysis/    FrameAnalyzerStub、AnalyzerRunner、Reconstructor│
│  ├── ois/         OIS 影像服务客户端（JSON + 二进制协议）              │
│  ├── dicom/       GDCM 序列 / RTSTRUCT 解析（纯 C++，不依赖 Qt/VTK）   │
│  ├── db/          SQLite 检测记录（Task/Actor 工作线程）               │
│  └── common/      路径、配置、日志（spdlog）、JSON 文件工具            │
└──────────────────────────────────────────────────────────────────────┘
```

### 分层原则

- **core 不依赖 UI**：`libcbct_core.so` 只链接 Qt Core/Gui/Sql/Network、spdlog、GDCM、DCMTK，不包含 Qt Widgets 和 VTK；可被测试或其它前端复用。
- **app 只通过 bridge 使用 core**：UI 不直接操作设备线程、数据库线程或网络对象，统一由 `app/bridge/*` 转发并转换数据类型（例如 core 的 `DicomVolumeData` → VTK `vtkImageData`）。
- **数据与算法解耦**：`core/dicom` 输出纯 STL 结构，`core/recipe` 是纯参数结构体，`core/device/plc/plc_blocks.h` 是客户端与 PLC 的唯一契约真源。

---

## 模块说明

### app（UI 层）

| 目录 / 文件 | 职责 |
|---|---|
| `app/main.cpp` | 程序入口：日志初始化 → `ClientCore::initialize()` → `MainWindow` |
| `app/ui/window/` | 主窗口、左侧功能栏、顶部工具栏、RTSTRUCT 轮廓列表弹窗 |
| `app/ui/acquisition/` | 采集启动页（配方/设备状态/患者信息/开始采集/检测记录）、配置对话框、2D 采集显示页 |
| `app/ui/view/` | 三视图面板、3D 体绘制面板 |
| `app/ui/view/engine/` | 从 DicomImageStudy 移植的三视图渲染引擎（见下文） |
| `app/bridge/` | 适配层：`ScanBridge`、`DetectorBridge`、`DicomBridge`、`OisBridge`、`RecipeBridge`、`RecordBridge` |

界面功能入口：

- 菜单：`文件`（打开 DICOM 目录/文件、RTSTRUCT、叠加图像）、`编辑`（测量模式、清除标注）、`视图`（三视图/采集/3D、布局、窗宽窗位预设、交互模式、轮廓列表、混合比例）、`窗口`、`帮助`。
- 工具栏：布局切换、测量/ROI/十字线/切片滚动等交互模式、窗宽窗位预设（骨窗/软组织/肺窗/腹部）、3D 预设、轮廓开关、边缘增强、隐藏边框、导出测量 CSV 等。

### core（业务核心层）

#### 1. `core/client_core.*` —— 进程内门面

单例 `ClientCore` 负责创建、持有并启动所有核心模块，提供 `recipeManager()`、`detector()`、`bufferPool()`、`imageDispatcher()`、`analyzer()`、`writer()`、`database()`、`ois()`、`plc()` 等访问器；`initialize()` 幂等加载配方/数据库，`shutdown()` 按依赖顺序停止各工作线程。

#### 2. `core/recipe/` —— 配方管理

- `recipe_params.h`：`Recipe` 聚合 `HvgParams`（kV/mA/曝光）、`DetectorParams`（分辨率/帧率/增益）、`GantryParams`（起止角/转速/帧数）、`ReconParams`（FDK 等重建参数，当前仅持久化预留）。
- `RecipeManager`：内存 CRUD + `recipes.json` 持久化，默认种子包含「成人头部 CBCT」「胸部低剂」「四肢」等配方。

#### 3. `core/device/plc/` —— PLC 通信与扫描客户端

- `iplc_transport.h` + `modbus_tcp_transport.*`：异步 Modbus TCP 传输（FC03/FC04/FC16），MBAP 帧解析、读写事务分别超时和匹配。
- `plc_blocks.h/.cpp`：客户端与 PLC 模拟器的寄存器契约（见「PLC 通信契约」）。
- `plc_client.*`：运行在 `plc-worker` 线程，50ms 一拍执行「读反馈块 → 推进状态机 → 写命令块」，支持链路故障检测、心跳检测、自动重连（1s→10s 退避）。

#### 4. `core/device/scan/` —— 扫描编排

- `scan_state.h`：内部 8 态（`Idle → Homing → ParamWriting → Ready → Acquiring → Stopping → Finished`，异常进入 `Fault`），对外压缩为 6 个 `HostStateCode` 写给 PLC；定义故障码（1..8 与 PLC 共用，21+ 为客户端本地原因）和停止等级（`Orderly / Quick / Abort`，只可升级）。
- `scan_sequencer.*`：纯状态机（无网络/UI 依赖），根据 PLC 快照、参数写入/回读结果、落盘预检、帧计数、角度/看门狗等输入产出动作：下发参数、做落盘预检、启动/停止平板、启动/收尾落盘、写 manifest 等。
- `projection_angle_table.*`：消费 PLC 反馈块中的 8 项触发角度环（按 `traceTotal` 增量），按帧序号（触发序号）查询对应实测角度；同时统计掉帧。

关键行为：

- 参数阶段先写参数块（FC16）再回读校验（FC03），并同步做落盘空间 + 写带宽预检；任何一步失败进入故障。
- `Acquiring` 阶段有 0 帧/帧间看门狗、掉帧比例检查；到达终止角时要求计划帧数已收齐才有序停止，避免「角度到终点但只保存了部分帧」。
- 停机后等待平板停止、下游队列排空、在线分析完成再收尾（有总超时保护）。

#### 5. `core/device/detector_simulator.*` + `his_projection_sequence.*` —— 模拟平板

- 从 `CBCT_SIM_PROJ_DIR` 读取 `image_rawA_*.his`（默认 1440×1440、720 帧），解析 HIS 头得到宽高/头长。
- 以「PLC 实测角速度 + 配方步长」推导帧间隔（拿不到时退回配方帧率），用 `QTimer` 驱动出帧；通过 `QElapsedTimer` 按经过时间计算应出帧数并追赶补帧，避免调度/IO 卡顿后永久少帧。
- 每帧从 `BufferPool` 取块并读入像素，角度优先按帧序号查 PLC 触发角度表，失败时按配方起始角 + 步长推算。
- 帧推入 `ImageDispatcher` 输入通道（Block 背压）。

#### 6. `core/device/image/` —— 图像分发与落盘

- `buffer_pool.*`：预分配固定数量（当前 32 块）1440×1440 像素缓冲块，`shared_ptr` 引用计数复用，避免采集期频繁分配。
- `image_dispatcher.*`：独立分发线程，把输入帧 fan-out 到三路：
  - **显示**：`DropOldest` 有界队列，只保留最新画面，不阻塞采集；
  - **在线分析**：`Block` 有界队列；
  - **实时落盘**：`Block` 有界队列，保证不静默丢帧。
- `projection_writer.*`：落盘线程，逐帧写 `data/acquisitions/<时间戳>_<短ID>/image_rawA_xxxxx.his`（100 字节头 + uint16 像素），每 256 帧 `fsync` 一次，收尾写 `AcquisitionManifest.json`（配方快照、帧角度/时间戳、汇总状态、分析结果、故障信息）。开始前执行 `preflight()`：检查磁盘空间（需求 ×1.2）并做多轮写带宽基准测试（取中位数，安全系数 1.1）。

#### 7. `core/device/analysis/` —— 在线分析

- `FrameAnalyzerStub`：逐帧抽样（步长 997）统计像素 min/max/mean 与坏帧数，用于模拟分析链路；
- `AnalyzerRunner`：独立分析线程，消费分析队列，begin/feed/finish 生命周期由扫描状态机驱动；
- `reconstructor.h`：离线三维重建接口定义（`Reconstructor`/`ReconRequest`/`VolumeData`），当前未接入具体 FDK 实现。

#### 8. `core/ois/` —— OIS 客户端

- `OisService` 运行在 `ois-worker` 线程，协议为「一行 JSON 请求 + 4 字节长度前缀 JSON 响应 + 二进制切片帧」；
- 支持查询检查/序列、下载序列到本地 `ois_downloads`，上传接口预留；
- 默认地址 `47.100.193.91:8080`，可用 `OIS_HOST` / `OIS_PORT` 覆盖。

#### 9. `core/dicom/` —— DICOM 解析

- `DicomSeriesLoader`：基于 GDCM 枚举目录内可成体序列（过滤 RTSTRUCT/RTPLAN/RTDOSE/REG），按空间位置排序切片，读取像素、spacing/origin/方向余弦、slope/intercept、窗宽窗位与元数据，输出 `DicomVolumeData`。
- `RtStructLoader`：读取 RTSTRUCT 的 `CLOSED_PLANAR` 轮廓，输出与 VTK/Qt 无关的 `RtStructureSet`。

#### 10. `core/db/` —— 检测记录数据库

- `DatabaseService` / `DatabaseWorker`：SQLite 单写者 Task/Actor 模型，任意线程通过 `insertRecord()` / `queryRecent()` 异步投递，结果经队列信号回到调用线程；
- 库文件位于应用数据目录 `client.db`（Linux 通常为 `~/.local/share/CBCT/CBCT Client/client.db`），表 `detection_record` 记录每次采集的配方、状态、帧数、备注和完成时间。

#### 11. `core/common/` —— 公共设施

- `app_paths.*`：应用数据、日志、数据库、采集/投影/OIS 目录及 PLC 连接参数（支持环境变量覆盖）。
- `log_service.*`：spdlog 多模块日志，写到可执行文件旁 `log/{app,ui,recipe,device,db,core,bridge,dicom,analysis}.log`；级别由 `CBCT_LOG_LEVEL` 控制。
- `json_file_io.*`：JSON 文件读写工具。

---

## 三视图渲染引擎（`app/ui/view/engine/`）

- **`ThreeViewPanel`**：门面，拥有 3 个 `QVTKOpenGLNativeWidget`、3 个 `VtkViewRenderer`、1 个 `ThreeViewController` 和 `ImageBlend`；负责布局切换（1×1/1×2/2×1/2×2/3×1）、窗宽窗位预设、轮廓/叠加图、边缘增强、隐藏边框、测量/ROI 导出。
- **`ThreeViewController`**：实现 `IViewController`，只依赖 `IViewRenderer` 抽象；协调三视图的切片同步、窗宽窗位广播、交互模式与策略分发，持有共享图像（`vtkWeakPointer`）。
- **`VtkViewRenderer`**：每视图封装 `vtkImageViewer2` + 图像层/叠加层双渲染层；通过 `IOverlayManager`（`SimpleOverlayManager` + 交叉线/距离/角度/信息/ROI/手绘/标尺/轮廓等 OverlayFeature）绘制标注；渲染用 16ms 单次定时器合并刷新。
- **事件链路**：Qt 鼠标事件 → `QVTKOpenGLNativeWidget` → VTK interactor 事件 → `VtkEventCallback` 转 `EventData` → 控制器按当前模式路由到交互策略 → 更新 overlay/切片/窗位 → `RequestRender()`。
- **`Volume3dPanel`**：基于 `vtkGPUVolumeRayCastMapper` 的体绘制，按 HU 定义骨窗/软组织窗传输函数，支持旋转/平移/缩放左键模式切换。

---

## 线程模型

| 线程 | 主要对象 | 说明 |
|---|---|---|
| 主线程（UI） | `MainWindow`、各 Panel、`DicomBridge`、VTK 渲染 | 界面事件、VTK 渲染、参数组装、信号槽 |
| `plc-worker` | `PlcClient`、`ScanSequencer` | 50ms 定时轮询 Modbus；扫描状态机的唯一写者 |
| `detector-worker` | `DetectorSimulator` | 按节拍从 `.his` 读帧并推入分发通道 |
| 分发线程 | `ImageDispatcher` | 三路 fan-out（显示 DropOldest / 分析 Block / 落盘 Block） |
| 分析线程 | `AnalyzerRunner` | 消费分析队列，输出 `AnalyzeResult` |
| 落盘线程 | `ProjectionWriter` | 逐帧写 `.his`、定时 fsync、写 manifest |
| `ois-worker` | `OisService` | OIS TCP 连接与下载 |
| `db-worker` | `DatabaseWorker` | SQLite 异步任务 |

线程间数据传递：

- 请求类接口（开始/停止/复位等）以槽 + `Qt::QueuedConnection` 投递到 `plc-worker`；
- PLC/扫描状态通过加锁快照读取（`snapshot()`/`scanState()`/`summary()`/`angleForFrame()`）；
- 帧数据用 `shared_ptr<ProjectionFrame>` + 预分配 `BufferPool` 零拷贝流转。

---

## 采集数据流

```
PLC (Modbus TCP，云端模拟器或真机)
   │  反馈块：状态/角度/速度 + 8 项触发角度环
   ▼
PlcClient (plc-worker) ── 驱动 ──► ScanSequencer 状态机
   │                                   │ 动作请求
   │ 触发角度表 ProjectionAngleTable   ├─ applyParams → 写参数块/回读校验
   │                                   ├─ diskCheck  → 落盘空间+带宽预检
   ▼                                   ├─ startDetector / startWriter
DetectorSimulator ◄── 角度查询 ───────┤
   │ 从 data/catphan/*.his 读帧        └─ stop / finishWriter / manifest
   ▼
BufferPool → ImageDispatcher ─┬─► 显示队列（DropOldest）→ AcquisitionImagePanel
                              ├─► 分析队列（Block）→ FrameAnalyzerStub
                              └─► 落盘队列（Block）→ ProjectionWriter
                                                        ├─ *.his（逐帧）
                                                        └─ AcquisitionManifest.json
```

一次完整采集的产物位于 `data/acquisitions/<YYYYMMDD-HHMMSS>_<短ID>/`：

- `image_rawA_00000.his` … 逐帧投影（100 字节 HIS 头 + 1440×1440×uint16）
- `AcquisitionManifest.json`：配方快照、帧数/文件完整性、帧角度与时间戳、分析摘要、故障与停止类型
- 同时向 SQLite `detection_record` 写入一条检测记录（成功/失败、帧数、备注）

---

## PLC 通信契约（摘要）

寄存器为 16-bit，32-bit 数值高字在前；角度/速度单位 milli-degree（×1000）。唯一契约真源：`core/device/plc/plc_blocks.h`。

| 区域 | 地址 | 内容 | 读写 |
|---|---|---|---|
| Holding | 0..3 | 命令块：`hostState`、`commandBits`、`heartbeatOut(u32)` | 客户端 FC16 每拍写 |
| Holding | 4..14 | 参数块：目标角(2)、速度(2)、kv、ma、曝光、起始角(2)、计划帧数、CRC16 | 客户端准备阶段写 + 回读校验 |
| Input | 0..34 | 反馈块：状态位、faultCode、heartbeatIn、当前角度(2)、速度(2)、triggerCount(2)、traceHead、traceTotal、8×TraceItem(idx+角度) | 客户端 FC04 每拍读 |

命令位：`Start / Stop / Reset / Home / ExposureEnable / QuickStop / Abort`。
状态位：`Running / InPosition / HomingDone / ServoEnabled / InterlockOk / Estop / Fault`。

客户端默认连接 `47.100.193.91:1502`（可覆盖），配套 PLC 模拟器为独立仓库 `plc_server`（同目录 `/home/szg/code/plc_server`）。

---

## 构建

### 依赖（Ubuntu 24.04 x86_64）

- 编译工具：`build-essential cmake ninja-build pkg-config`
- Qt5：`qtbase5-dev libqt5opengl5-dev`（Core/Gui/Widgets/Sql/Network/Concurrent）
- VTK9：`libvtk9-dev libvtk9-qt-dev`（组件含 GUISupportQt、RenderingVolumeOpenGL2、InteractionImage 等）
- DICOM：`libgdcm-dev libdcmtk-dev`
- 日志：`libspdlog-dev`
- 运行时 OpenGL：`libgl1 libglu1-mesa libopengl0 libglx0 libegl1 libgl1-mesa-dri`

### 编译

```bash
# 构建目录约定放在源码树外：../cbct_client-build
cmake -B ../cbct_client-build -S . -G Ninja
cmake --build ../cbct_client-build -j"$(nproc)"

# 产物
#   ../cbct_client-build/libcbct_core.so.0.1.0
#   ../cbct_client-build/cbct_client
```

> 仓库中的 `build.sh` 为早期脚本，使用前请确认其 Qt 包版本与当前 CMake 配置（Qt5）一致；以 CMake 命令为准。

### 运行

```bash
../cbct_client-build/cbct_client
```

在发布包里请通过包根目录的 `run_client.sh` 启动，脚本会自动设置 `LD_LIBRARY_PATH` 以及 `CBCT_SIM_PROJ_DIR`、`CBCT_OIS_DOWNLOAD_DIR`、`CBCT_ACQ_DIR` 指向包内 `data/` 目录。

---

## 配置项（环境变量）

| 变量 | 作用 | 默认值 |
|---|---|---|
| `CBCT_PLC_HOST` | PLC（模拟器/真机）地址 | `47.100.193.91` |
| `CBCT_PLC_PORT` | PLC Modbus TCP 端口 | `1502` |
| `CBCT_SIM_PROJ_DIR` | 模拟投影 `.his` 序列目录 | `/home/szg/code/cbct_client/data/catphan` |
| `CBCT_OIS_DOWNLOAD_DIR` | OIS 序列下载目录 | `/home/szg/code/cbct_client/data/ois_downloads` |
| `CBCT_ACQ_DIR` | 采集落盘根目录 | `/home/szg/code/cbct_client/data/acquisitions` |
| `OIS_HOST` / `OIS_PORT` | OIS 服务地址 | `47.100.193.91` / `8080` |
| `CBCT_LOG_LEVEL` | 日志级别 `trace/debug/info/warn/error` | `info` |

> 注意：投影/下载/采集目录的默认值是开发机绝对路径；部署或换机器时请用环境变量覆盖（发布包脚本已处理）。

---

## 目录结构

```
cbct_client/
├── CMakeLists.txt
├── build.sh
├── app/
│   ├── main.cpp
│   ├── bridge/                 # app ↔ core 适配层
│   └── ui/
│       ├── window/             # 主窗口 / 左侧栏 / 工具栏 / 轮廓列表
│       ├── acquisition/        # 采集面板 / 2D 显示 / 配方对话框
│       └── view/               # 三视图 / 3D 面板 + engine 渲染引擎
├── core/
│   ├── client_core.*           # 单例门面
│   ├── common/                 # 路径 / 日志 / JSON 工具
│   ├── recipe/                 # 配方模型与管理
│   ├── device/
│   │   ├── plc/                # Modbus 传输、寄存器契约、PLC 客户端
│   │   ├── scan/               # 扫描状态机、角度表
│   │   ├── image/              # 缓冲池、分发器、落盘
│   │   ├── analysis/           # 在线分析 / 重建接口
│   │   ├── detector_simulator.*
│   │   └── his_projection_sequence.*
│   ├── ois/                    # OIS 客户端
│   ├── dicom/                  # DICOM / RTSTRUCT 解析
│   └── db/                     # SQLite 检测记录
├── resources/                  # 图标与样式
└── data/                       # 本地模拟数据（.gitignore 忽略，约 2.8GB）
    ├── catphan/                # 模拟投影 HIS 序列
    ├── ois_downloads/
    └── acquisitions/           # 采集落盘输出
```

---

## 已知限制 / 预留接口

- 当前为**模拟采集**阶段：平板为 `DetectorSimulator`（读固定 `.his` 序列），在线分析为 `FrameAnalyzerStub`，真正的 FDK 等三维重建尚未接入（`Reconstructor` 仅有接口）。
- OIS 上传接口（`uploadSeries`）仅预留，当前返回未实现。
- `data/` 体积较大（含 ~2.8GB 模拟投影），不纳入 git 仓库，按发布包或外部存储分发。

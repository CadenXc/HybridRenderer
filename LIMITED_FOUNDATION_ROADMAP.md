# HybridRenderer“有限底座”差距分析与后续路线

> 审计日期：2026-10-12
> 审计提交：`f545f7d`（`feat(render-graph): alias disjoint transient images`）
> 项目定位：Vulkan 1.3 混合渲染技术实验平台，而不是通用游戏引擎
> 本文目标：回答“距离可以长期承载渲染实验的有限底座，还缺什么，以及做到哪里应当停止继续造底层”。

> **实施状态（2026-10-12）：本地 v0.3 有限底座已完成。** 第 3～5 节保留最初审计时发现的问题与推理过程；第 6、8 节及本节记录实施后的状态，阅读时不要把初始缺口误认为当前缺口。这里的“完成”指当前工作树已经具备接入、观察、比较和复现实验的最小闭环，不表示生产级引擎、跨 GPU 验证或远端 Release 已完成。

---

## 0. 实施结果与证据边界

### 0.1 结论

有限底座已经达到预先定义的停止条件：后续不应继续为了“更像引擎”而扩张基础设施，而应进入由具体图形学问题驱动的垂直实验。当前已建立的闭环是：

```text
声明 Pass 与资源
  → 编译 dependency/layer/lifetime/alias
  → 运行时观察 snapshot/barrier/timing/memory
  → 用固定输入执行 workload-on/off A/B
  → 导出 CSV + Render Graph JSON + capture
  → 用测试、SPIR-V validation 与 GPU smoke 约束回归
```

### 0.2 本轮新鲜证据

| 证据 | 结果 | 能证明什么 | 不能证明什么 |
|---|---|---|---|
| VS2026 Debug 构建 + CTest | 8/8 通过 | 当前工作树的 CPU 测试程序与引擎能重新链接 | 不能替代 GPU validation |
| VS2026 Release 构建 + CTest | 8/8 通过 | Release 配置没有仅 Debug 才能工作的依赖 | 不是跨编译器/跨平台证据 |
| `spirv-val --target-env vulkan1.3 --scalar-block-layout` | 25/25 模块通过 | 当前生成的 SPIR-V 满足所选验证环境 | 不证明 shader 算法或画质正确 |
| Debug `--render-path-smoke` | Forward、Hybrid、RayTracing、resize 全部 PASS | 三条路径、切换、重建、截图和退出在 RTX 5070 Ti 上可执行 | 不外推到其他 GPU 或非 RT 硬件 |
| aliasing on/off 固定输入 A/B | 两张 Hybrid PNG 的 SHA-256 均为 `F78B6BC4AD8161AEFDEAEB6D20AFDAFF3C60576D0D36C433A1B2BEB564C49EE4` | 本次固定场景中启用 aliasing 未改变最终 8-bit 输出 | 不覆盖所有资源尺寸、格式和时序 |
| Release `--hybrid-benchmark-smoke` | full/minimal 均 PASS，JSON 可解析 | workload-off、拓扑、GPU/CPU 时间与 VMA 指标来自同一次自动化实验 | 单次短 benchmark 不用于宣称普遍性能收益 |
| 关闭 RT/SVGF 的最小拓扑 | 24 pass 降为 6 pass | effect-off 会移除 RT/SVGF 工作，而非只让结果不参与合成 | neutral clear pass 仍有极小成本 |
| Render Graph 资源统计 | full：42 images / 30 allocations / 353,894,400 bytes；minimal：11/11/117,964,800 | aliasing 在 full 图中复用了 12 个 transient allocation | VMA allocation bytes 不是进程完整显存占用 |
| Debug smoke 日志 | 无 Vulkan/synchronization validation 报错，VMA 无泄漏 | 被执行路径未触发验证层报告，退出顺序完成 | “日志无报错”不等于规范与所有路径形式化正确 |

生成的本地证据位于构建目录，例如：

- `build/vs2026/Sandbox/Debug/render-path-smoke-results/run-20261012-105651-397/`；
- `build/vs2026/Sandbox/Release/hybrid-benchmark-results/run-20261012-105409-762/`。

这些是本地生成物，不应直接作为源码提交；需要发布 v0.3 时再选择截图、JSON、CSV 和日志摘要作为 Release artifact。

### 0.3 有意保留的边界

- 只在 NVIDIA RTX 5070 Ti 上取得本轮 GPU 证据；真正的 non-RT 硬件路径仍明确标为未验证。
- Render Graph 当前按 whole image 跟踪状态，没有 mip/layer subresource 调度；等 Hi-Z、Bloom 等真实需求出现再扩展。
- execution layer 是依赖层，不是 async compute；当前仍通过单 graphics queue 提交。
- benchmark 的 CPU 指标是应用观察到的 frame interval，不是纯 command-recording 时间；whole-graph GPU timestamp 也不包含 present。
- 中间信号已有 debug view；任意 HDR/浮点资源的通用 readback 统计留给具体实验实现，不继续扩张成通用分析框架。
- 本轮未创建 commit、未 push、未打 tag 或 GitHub Release；`output/` 是既有用户文件，保持不动。

---

## 1. 结论先行

HybridRenderer 已经不再是“先把 Vulkan 窗口跑起来”的早期项目。它已经具有三条渲染路径、Render Graph、光追、TAA、SVGF、历史资源、自动截图、图像比较、GPU timestamp、benchmark、CPU 单元测试、CI 和两个正式 Release。初始审计发现了以下四个闭环缺口；它们已在当前工作树中完成：

1. **当前源码必须重新回到可构建状态。** 本轮从 `f545f7d` 新鲜执行 Debug 构建时失败；刚开始运行的 8 个 CTest 使用了旧二进制，因此“测试全绿”不能证明当前提交有效。
2. **Render Graph 的编译结果需要可观察。** 当前已经计算 dependency、execution layer、resource lifetime 和 alias group，但这些信息没有形成稳定的只读诊断模型，barrier 也仍在 Execute 录制时即时生成。
3. **实验开关必须真正改变工作负载。** 当前 Hybrid 在 RT 与 TLAS 可用时仍注册三个 RT producer；部分 render flag 只控制 shader 贡献，不移除 dispatch，因此不能直接用开关前后代表某项效果的真实 GPU 成本。
4. **实验基线需要从“单 GPU、小场景、局部指标”扩展为可重复的研究协议。** 现有自动化非常有价值，但主要证据仍来自 RTX 5070 Ti、Box 和 texture card，不能外推到其他 GPU、复杂几何、不同材质或所有运动模式。

因此，v0.3 的目标被限定为：

> **v0.3 = 可构建的 Render Graph + 可观察的编译/同步/alias 结果 + 可信的实验开关与测量。**

当前工作树已经满足经过收敛后的第 8 节退出条件。底座建设应暂时停止，项目进入“一个研究问题驱动一个垂直切片”的节奏。

---

## 2. “有限底座”究竟是什么

有限底座不是一个缩小版 Unreal Engine，也不是预先抽象所有未来需求。它只负责让新的渲染实验满足五件事：

```text
能够接入
  → 能够正确执行
  → 能够观察中间状态
  → 能够与 baseline 比较
  → 能够复现实验结论
```

### 2.1 底座必须提供的能力

| 能力 | 对渲染研究的意义 | 完成标准 |
|---|---|---|
| 稳定帧循环与资源生命周期 | 实验结果不能建立在 UAF、错误 layout 或未完成 GPU 工作上 | resize、切换路径、加载/卸载场景、退出均 validation-clean |
| 声明式 Pass 接入 | 新算法只需声明输入、输出和访问方式 | 新增 compute/graphics/ray tracing pass 不需要改帧循环 |
| 可解释的 Render Graph | 知道 Pass 为什么排序、资源何时存活、为什么有 barrier | Inspector/导出能展示 dependency、layer、lifetime、alias、barrier |
| 稳定 CPU/Shader ABI | shader 变量和 C++ 数据不能靠位置巧合对上 | reflection、named binding、sizeof/offsetof 和 shader validation 有 gate |
| 可重复输入 | 不同实现必须面对同一场景、相机、seed、分辨率和参数 | capture/benchmark metadata 足以重放条件 |
| 可比较输出 | “更好”和“更快”要有对照 | 保存图片、差分、CPU/GPU 时间与显存数据 |
| 能力降级 | 平台边界必须显式，而不是运行到一半失败 | capability report 决定路径；无 RT 时能稳定进入非 RT 路径 |

### 2.2 明确的非目标

以下内容目前不属于有限底座，不应因为“以后可能需要”而提前实现：

- 通用跨 API RHI（Vulkan/D3D12/Metal 同时支持）；
- ECS、脚本、动画、物理、网络和完整关卡编辑器；
- 通用节点式 Render Graph 编辑器；
- 真正的多队列 async compute 调度器；
- 通用 shader hot reload 与材质图系统；
- 任意格式、任意尺寸的激进 memory aliasing；
- 在没有具体算法需求前实现 buffer aliasing、稀疏资源或 bindless 虚拟纹理；
- 为了“像成熟引擎”而做的大规模目录和接口重写。

这些能力不是没有价值，而是它们必须由明确实验倒逼。否则底座会永远没有完成日期。

---

## 3. 初始审计证据基线（历史记录）

### 3.1 实施前的验证

#### 工作树

- 当前分支：`master`。
- 当前提交：`f545f7d`。
- 本地相对 `origin/master` ahead 2。
- 唯一可见未跟踪项是 `output/`，其中包含历史分析 PDF；本轮未修改或删除。

#### CTest 的陷阱

本轮首先执行：

```powershell
ctest --test-dir build/vs2026 -C Debug --output-on-failure
```

8/8 测试通过，但随后执行新鲜构建：

```powershell
cmake --build --preset vs2026-debug --parallel 2
```

构建失败，核心错误为：

```text
RenderGraph.cpp: m_AliasAccessStates: undeclared identifier
```

`RenderGraph.cpp` 在 alias group 失效、alias 切换 barrier 和资源销毁中使用了 `m_AliasAccessStates`，但 `RenderGraph.h` 只声明了 `m_AliasingInitialized` 与 `m_AliasFirstUsePending`，没有声明 alias access state 类型和容器。

因此证据必须表述为：

- **【构建/运行已验证】当前 `f545f7d` Debug 构建失败。**
- **【构建/运行已验证】旧构建目录中的 8 个 CTest 二进制能够通过。**
- **不能声称当前 HEAD 的测试通过。** 只有重新构建成功后再运行 CTest，才能把两条证据连接起来。

这也是底座需要固定的一条工程规则：

> 测试结论必须来自“同一源码提交新鲜构建出的测试程序”，不能只运行缓存二进制。

### 3.2 已有 Release 证据

`V0.2_CHECKLIST.md` 记录了以下边界明确的成果：

- TAA history 覆盖 camera motion/cut、resize、path switch、scene replacement 与 recovery；
- SVGF 覆盖 off、spatial-only、temporal-only、temporal+spatial；
- Box 和 TextureCoordinateTest 两个可分发 fixture；
- two-object Hybrid signal view、paired SVGF on/off 和 GPU pass benchmark；
- RTX 5070 Ti、1600×900 下的本地 Debug/Release、SPIR-V、GPU smoke 与 synchronization validation；
- Windows CI 的 VS2022 Release build 与八个 CTest executable。

这些足以证明 v0.2 是一个有证据的里程碑，但边界仍是：单一 GPU 家族、少量场景、固定区域指标和被执行到的 flag/path 组合。

---

## 4. 初始底座成熟度矩阵（历史记录）

状态含义：

- **可用**：已经足以承载后续实验，但仍需持续测试；
- **部分闭环**：主路径存在，缺少观察、验证或平台覆盖；
- **阻塞**：会使新实验建立在不可信基线上；
- **按需再做**：不是当前有限底座的必要条件。

| 模块 | 当前状态 | 代码证据 | 距离有限底座的缺口 |
|---|---|---|---|
| 构建与 CI | **阻塞** | `CMakePresets.json`、`.github/workflows/windows-ci.yml` | 当前 HEAD 构建失败；CI 还未覆盖本地 ahead 2；没有显式 `spirv-val`/format gate |
| 帧循环与 swapchain | 可用 | `Application.cpp:246-276`、`Renderer.cpp:390-552` | 仍有每帧黄色 transfer clear 等调试遗留；更多平台/resize 压力证据不足 |
| Vulkan capability | 部分闭环 | `VulkanDevice.cpp:18-32,179-304` | base/RT feature 查询已建立；无 RT fallback 仍打印“not fully validated” |
| Render Graph 依赖 | 可用 | `RenderGraph.cpp:604-759` | 已有 RAW/WAR/WAW、layer、cycle rejection；诊断信息未产品化 |
| Render Graph barrier | 部分闭环 | `RenderGraph.cpp:765-850` | whole-image、单 mip/layer；storage stage 采用 compute+RT 的保守范围；没有 barrier inspector |
| Render Graph aliasing | **阻塞** | `RenderGraph.cpp:392-600,765-815` | 当前编译失败；CPU plan test 有，但尚无当前 HEAD 的 GPU/validation/画质/显存节省证据 |
| History contract | 可用 | `ReadHistorySafe`、`InvalidateHistory`、TAA/SVGF smoke | 已覆盖主要失效事件；任意未来 temporal pass 仍需声明自己的 reset contract |
| Shader/descriptor ABI | 可用 | `Shader.cpp`、`ExecutionContext.cpp`、`ShaderAbiTests.cpp` | named binding 已形成；CI 仍应加入 SPIR-V validation，而不仅是 `glslc` 编译 |
| 场景与资产 | 部分闭环 | `Scene.cpp`、`AssetImporterTests.cpp`、两个 smoke asset | 缺少中等复杂度、可再分发、固定灯光/材质的研究场景 |
| Capture/回归 | 部分闭环 | `Renderer.cpp:129-268`、`ImageRegression.cpp` | 支持最终 swapchain PNG 和差分；任意 RG 中间资源/HDR 数据导出不足 |
| Benchmark | 部分闭环 | `BenchmarkRecorder`、`BenchmarkCsvWriter`、Editor UI | 主要是 per-pass timestamp；缺少 whole-frame GPU、CPU frame 与 VRAM；开关不总能移除 dispatch |
| Inspector/可观测性 | 部分闭环 | GPU timing UI、Mermaid export、debug labels | dependency/lifetime/alias/barrier 没有统一 snapshot 与 UI |
| 多队列调度 | 按需再做 | device 获取 compute queue，但 frame 只 submit graphics queue | 当前 layer 是逻辑分层，不是 async compute；现阶段不需要补成多队列系统 |
| 跨平台 | 按需再做 | Windows/Visual Studio workflow | Windows-only 对个人 Vulkan 实验平台可以接受，应诚实标注而非立即移植 |

---

## 5. 初始逐层差距分析（已据此实施）

### 5.1 第一优先级：恢复“当前 HEAD 可构建”

#### 现象

`RenderGraph.cpp` 期待一个按 alias owner 索引的状态表，字段包括：

- 当前占用 allocation 的逻辑资源；
- 前一 alias 使用者累积的 stage；
- 前一 alias 使用者累积的 access；
- 该状态是否有效。

但对应类型与 `m_AliasAccessStates` 容器没有进入 `RenderGraph.h`。

#### 为什么这是 P0

这不是“aliasing 功能尚未完美”，而是当前提交无法生成库和可执行程序。后续 Inspector、benchmark 或新效果都不能建立在无法新鲜构建的提交上。

#### 最小验收

1. 补齐 alias access state 的所有权与初始化契约；
2. Debug/Release 均从当前 HEAD 新鲜构建；
3. 新构建出的 8 个 CTest executable 全部通过；
4. 所有 shader 重新生成并经 `spirv-val --target-env vulkan1.3 --scalar-block-layout`；
5. aliasing on/off 在固定场景下输出一致或处于解释过的容差内；
6. synchronization validation 不报告 alias allocation 上的 RAW/WAR/WAW；
7. resize、graph rebuild、scene replacement、path switch 和 shutdown 后没有 VMA leak。

#### 应新增的防回归约束

- CI 必须先 build 再运行测试；当前 workflow 已这样做，但本地验证说明中也必须保持这一顺序；
- aliasing 代码的头文件状态与 `.cpp` 行为应由一个最小编译测试自然覆盖；
- Release 前从干净构建目录执行，而不是只复用开发目录。

### 5.2 Render Graph：从“能调度”到“能解释”

#### 已有正确基础

`BuildDependencyGraph()` 已经按资源维护 `lastWriter` 和 `readersSinceLastWrite`：

- RAW：reader 依赖最近 writer；
- WAW：新 writer 依赖最近 writer；
- WAR：新 writer 依赖上次 write 之后的所有 reader；
- `BuildExecutionLayers()` 通过 indegree/Kahn 过程生成稳定 layer，并拒绝 cycle。

`UpdateResourceLayerLifetimes()` 使用 execution layer，而不是简单的 Pass 添加序号，计算 `firstLayer/lastLayer`。这为保守 aliasing 提供了合理基础。

#### 当前缺口 1：编译结果没有统一快照

现有公开接口只有零散数据：

- `GetParallelLayers()`；
- `GetPassDependencies()`；
- `GetAliasOwner()`；
- `GetLatestTimings()`；
- `ExportToMermaid()`。

建议建立不依赖 ImGui 的 `RenderGraphDebugSnapshot`：

```text
RenderGraphDebugSnapshot
├── passes[]
│   ├── name / type / layer
│   ├── predecessors
│   └── declared inputs / outputs
├── resources[]
│   ├── name / format / extent / usage / flags
│   ├── producer / consumers
│   ├── firstLayer / lastLayer
│   ├── history / external / persistent
│   └── aliasOwner / allocation group
└── barriers[]
    ├── pass / resource
    ├── src stage/access/layout
    └── dst stage/access/layout
```

这样 Editor、JSON、测试和未来 RenderDoc 标注都读取同一份诊断事实，而不是各自进入 Render Graph 私有容器。

#### 当前缺口 2：barrier 不是 Compile 的显式产物

dependency/layer/alias 在 `Compile()` 形成，但 image barrier 在 `Execute()` 调用 `BuildBarriers()` 时根据 `currentState` 即时生成。这不必立即重写，但 Inspector 必须明确区分：

- **静态计划**：Pass 声明要求的 target state；
- **本帧实际记录**：由前一状态推导出的 barrier；
- **GPU 真正执行**：发生在 `vkQueueSubmit` 之后。

第一版可以在录制 barrier 时追加 debug record，下一帧展示；不需要先写一个全新的离线同步编译器。

#### 当前缺口 3：whole-image 状态模型

当前 barrier 的 `subresourceRange` 固定为 mip 0、array layer 0。对于现有大多数单 mip 2D render target 是可用的，但以下实验会要求扩展：

- Bloom mip chain；
- hierarchical Z；
- cubemap 各 face/mip 独立生成；
- texture streaming；
- 同一 image 的不同 mip 同时作为读写目标。

这项不应现在盲目实现。正确的触发条件是：**第一个明确实验需要同一 VkImage 的多个 subresource 具有不同状态。** 在此之前，文档和断言应明确当前限制，避免静默错误。

#### 当前缺口 4：layer 不等于 GPU 并行

`Execute()` 对每个 layer 先构建 barrier，再在同一个 graphics command buffer 中逐个录制 Pass，最后由 `Renderer::EndFrame()` 一次提交到 graphics queue。虽然 device 取得了 compute queue，但当前帧没有把 layer 拆成多队列 submit。

因此：

- layer 目前是 dependency 深度、稳定执行次序和 lifetime/alias 分析工具；
- 同层 Pass 不代表已经并行执行；
- 不应在 README、UI 或 Blog 中把它直接宣传为 async compute；
- 多队列调度不属于当前有限底座，除非未来 profile 证明某个 compute pass 值得并行。

### 5.3 Aliasing：从“算法已写”到“优化已证实”

#### 当前实现的保守策略

`PlanImageAliases()` 只选择：

- 物理 image 尚未创建；
- 有有效 lifetime；
- 首次访问不是 read；
- 非 history、non-persistent、non-external；
- 非 depth；
- descriptor 的 width/height/format/samples/usage 完全一致；
- `previous.lastLayer < next.firstLayer`。

这是一套适合第一版的保守规则。它放弃一部分潜在节省，换取更容易解释的安全边界。

#### 仍缺少的证据

当前测试主要验证 compile-only alias plan，即逻辑资源的 `aliasOwner`。要宣称“显存复用已经完成”，还需要 GPU 侧证据：

1. owner VkImage 持有 allocation，child VkImage 不释放 allocation；
2. child 在 owner allocation 上创建成功；
3. alias 切换前的 global memory barrier 与新 VkImage 的 layout transition 都被录制；
4. graph rebuild 后 lifetime 变长时，旧 alias group 被安全拆开；
5. owner 最后销毁，child 先销毁；
6. on/off 捕获画面一致；
7. VMA allocation count/bytes 的差值与计划一致；
8. validation 和 synchronization validation 均为 0 error。

#### 不应立即做的优化

- 不需要马上允许不同 format alias；
- 不需要马上按 memory requirements 而非完整 descriptor 做最大化装箱；
- 不需要马上 alias depth/history/external image；
- 不需要马上做跨帧 alias。

第一版的研究价值是“生命周期如何安全转化为物理 allocation 复用”，不是写出最激进的 allocator。

### 5.4 Vulkan 后端与 capability/fallback

#### 已有基础

`VulkanDevice.cpp` 已经：

- 查询 core、Vulkan 1.2、Vulkan 1.3 与 RT feature chain；
- 区分 base requirements 和 RT requirements；
- 只在 RT extension 与 feature 都满足时启用 RT；
- 打印 capability matrix；
- 在 RT 不可用时保留非 RT 路径。

这是比最初“直接把 feature 设为 VK_TRUE”更可靠的实现。

#### 仍需验证的边界

- 当前代码自己仍提示 non-RT fallback 未充分验证；
- 现有 GPU smoke 主要来自 NVIDIA RTX 5070 Ti；
- Ray Traced path 无 RT/TLAS 时回退到 `ForwardPass`，Hybrid 使用 clear fallback，但还需要在真实无 RT 设备或软件/另一设备上执行；
- 必须确认 Editor 不会让用户选择一个实际上不可用却表现为“成功”的路径；
- capability report 应进入 capture/benchmark metadata，而不只是启动日志。

有限底座不要求支持所有 GPU，但要求失败和降级行为可解释：

```text
硬件能力
  → 可用 RenderPath
  → 可用效果开关
  → 实际构建的 Pass topology
  → 捕获文件中的 capability metadata
```

### 5.5 实验开关与真实工作负载

这是当前最容易让 benchmark 得出错误结论的地方。

`HybridRenderPath::BuildGraph()` 只要 RT 与 TLAS 可用，就加入：

- `RTShadowPass`；
- `RTReflectionPass`；
- `RTDiffuseGIPass`。

Shadow/AO/Reflection/GI 的 render flag 主要影响 shader 最终贡献，不一定移除 producer dispatch。`V0.2_CHECKLIST.md` 已经明确记录：minimal profile 仍有约 0.103 ms 的三个 RT producer 成本。

在研究平台中，“关闭效果”至少要区分两个概念：

1. **Contribution Off**：Pass 仍运行，只是不把结果混入最终画面；适合画质 A/B，保证其他执行条件接近。
2. **Workload Off**：Pass 从图中移除；适合测量该技术的真实 GPU 成本。

建议 UI、benchmark metadata 和代码 API 明确区分这两种模式。有限底座至少应能生成 workload-off topology，否则“某技术耗时多少”无法准确回答。

### 5.6 Capture、图像回归与中间资源

#### 已有基础

- swapchain image 经 transfer copy 到 readback buffer；
- PNG capture；
- baseline signature；
- per-channel threshold、different pixel count、max difference、RMSE；
- difference image；
- 多种 composition debug display mode；
- warm-up、稳定帧判断和自动 smoke sequence。

#### 缺口

最终 swapchain PNG 已经过 tone mapping、可能的 sRGB 编码和 debug visualization。它适合“用户最终看到什么”的回归，但不能替代算法中间数据：

- HDR radiance 的负值、NaN/Inf、极高亮度会在最终输出中被压缩；
- variance、moments、motion、depth 的定量含义经过可视化后改变；
- 同一 RGB8 差值不能直接代表辐射度误差。

有限底座的下一步不必实现完整 EXR 管线，但建议至少提供一种“指定 RG resource 的原始/浮点统计导出”：

- min/max/mean；
- NaN/Inf count；
- 可选直方图；
- resource format、extent、frame index 与 capture signature。

等第一个需要 HDR 定量比较的实验到来时，再增加 EXR 或 float buffer 导出。

### 5.7 Benchmark：从 Pass 表格到研究数据

现有 `BenchmarkRecorder` 已经支持 warm-up、样本收集、average/P50/P95 和 CSV，这是很好的基础。仍需补齐：

- **whole-frame GPU 时间**：不能简单把 per-pass timestamp 相加当作端到端延迟；
- **CPU frame 时间**：Render Graph compile/rebuild、scene update 和 command recording 的成本；
- **VRAM/VMA 指标**：尤其是 aliasing on/off 的 allocation count/bytes；
- **workload topology**：CSV 需要记录实际 Pass 列表，而不只是 flag 数字；
- **驱动与 capability**：已有部分 metadata，应进一步结构化；
- **场景版本**：asset hash/fixture version，防止同名场景内容变化。

不需要立即实现复杂 profiler。v0.3 的最低目标是让一次实验能够回答：

```text
同一场景、相机、seed、分辨率和 topology 下，
算法 A 与 B 的最终画面差异、whole-frame GPU、关键 Pass GPU、CPU frame、
以及 allocation bytes 分别是多少？
```

### 5.8 场景与资产：从 smoke fixture 到研究 fixture

Box 适合检查 face、motion、history 和基础 lighting；TextureCoordinateTest 适合检查纹理方向与可见性。但它们无法充分暴露：

- 复杂遮挡和接触阴影；
- glossy/roughness 梯度；
- 薄几何、alpha test 和高频法线；
- 大尺度间接光与漏光；
- 多物体 motion/disocclusion；
- 大场景下的 AS、descriptor 和资源压力。

建议有限底座固定三类 fixture，而不是不断添加任意模型：

1. **解析型小场景**：Box/quad/球阵列，用于知道“正确答案大致长什么样”；
2. **材质与时域场景**：纹理卡、roughness/metallic 梯度、运动物体和遮挡边界；
3. **中等复杂度 showcase 场景**：许可清晰、可再分发或可脚本下载，固定 camera/light/transform。

每个 fixture 都必须有许可证、版本、默认相机、灯光、预期可见特征和适用测试，而不是只放一个 glTF 文件。

### 5.9 CI 与工程卫生

#### 当前 CI 的价值

Windows CI 会 recursive checkout、安装 Vulkan SDK、VS2022 Release build 并运行八个 CTest executable。它能防止大量 C++/shader/ABI/Render Graph 回归。

#### 尚未覆盖

- GPU execution 与 validation；
- synchronization validation；
- 明确的 `spirv-val --scalar-block-layout`；
- clang-format 检查；
- Debug configuration；
- 无 RT capability 路径；
- NVIDIA 之外的硬件。

有限底座的 CI 不必拥有 GPU runner。建议只补低成本、高收益项：

1. shader compile 后显式运行 `spirv-val`；
2. format check 只检查项目自有改动文件；
3. 保留 Release build + CTest；
4. GPU smoke 继续作为带 metadata 的本地 release gate。

#### 当前仓库卫生问题

- `.gitignore` 忽略 `docs/`，但部分 docs 已被历史提交跟踪；新的 docs 默认不会出现在 status 中，容易丢失；
- `output/` 未被忽略，目前保存历史 PDF；应决定它是 Release artifact、tracked output，还是本地生成目录；
- `scripts/CompileShaders.ps1` 仍包含机器特定 Vulkan SDK 路径，而主 CMake 已正确使用 `Vulkan::glslc`；脚本应删除、参数化或明确标为本地辅助工具；
- `RenderGraph.cpp` 直接 include ImGui 并绘制 timing，核心编译器与 Editor 表现层仍有耦合。v0.3 snapshot 可以逐步把 UI 移到 `EditorLayer`，不必一次大重构。

---

## 6. 推荐路线：做到哪里算“底座完成”

### 阶段 0：恢复绿色主干

目标：当前 aliasing 提交从“代码存在”变为“可新鲜构建和验证”。

- [x] 补齐 `m_AliasAccessStates` 类型、成员和 reset/lifetime 规则；
- [x] Debug 与 Release 新鲜构建；
- [x] 新构建的 8 个 CTest executable 全通过；
- [x] 25 个 SPIR-V 经 `spirv-val`；
- [x] aliasing 固定场景 GPU smoke；
- [x] validation + synchronization validation 在已执行路径中无报告；
- [x] aliasing on/off 固定输入 PNG 内容一致；
- [x] VMA allocation count/bytes 证明实际物理分配减少；
- [x] resize、rebuild、scene/path switch、scene replacement、shutdown 自动化覆盖。

**退出条件：** 当前 HEAD 能被 CI/本地从源码重新生成，aliasing 不再只是 compile-only plan。

### 阶段 1：v0.3 Render Graph Debug Snapshot

目标：让 Render Graph 的决定成为可测试的数据，而不是只能读私有成员或猜测。

- [x] 定义与 ImGui 无关的 snapshot 数据结构；
- [x] 导出 Pass type、dependency、layer、input/output 与 GPU duration；
- [x] 导出 resource description、producer/consumer、lifetime、flags；
- [x] 导出 alias group、理论 saved allocations 与物理分配统计；
- [x] 在 Execute 录制本帧实际 barrier debug record；
- [x] 单元测试 snapshot 的稳定顺序、空 graph、history、external 与 alias；
- [x] Mermaid 从 snapshot 生成，避免两套事实来源。

**退出条件：** 给定一个最小 graph，不读 RenderGraph 私有实现也能解释它为什么形成这些 layer、alias 与 barrier。

### 阶段 2：最小 Inspector 与导出

目标：让使用者在运行时看懂当前实验 topology。

- [x] Pass 表：name/type/layer/predecessors/GPU time；
- [x] Resource 表：format/extent/lifetime/producer/consumers；
- [x] Aliasing 表：owner/members/saved allocations 与 VMA allocation；
- [x] Barrier 表：resource、src/dst stage/access、layout transition；
- [x] Resource 行直接列出 producer/consumer，能够反查数据来源与去向；
- [x] 导出 JSON（机器读取）与 Mermaid（人类阅读）；
- [x] UI 只消费 snapshot，不直接修改 graph。

第一版不需要节点拖拽、缩放、自动布局动画或 graph 编辑。

**退出条件：** 一张 Inspector 截图和一份 JSON 足以解释一次 Hybrid 帧的主要资源流。

### 阶段 3：实验协议闭环

目标：让未来每个效果都能做可信 A/B。

- [x] 区分 contribution-off 与 workload-off，关闭 effect 会重建 topology；
- [x] benchmark 记录真实 topology；
- [x] 增加 whole-RenderGraph GPU、CPU-observed frame 与 VMA memory 指标；
- [x] 固定 Box fixture、camera、lighting、temporal sequence、resolution 与版本名；
- [x] GPU/driver/RT capability/path/flags/topology/scene version 写入结果；
- [x] genuine non-RT hardware 明确标为未验证，不伪装成已有证据；
- [x] CI 增加显式 `spirv-val`。

**退出条件：** 同一机器上重复运行一次实验，可以得到可比较的图片、差分、时间和内存数据；另一位开发者能根据 metadata 重建输入条件。

### 阶段 4：停止底座开发，进入 v0.4 技术实验

到这里不要继续“顺手”增加基础设施。选择一个研究问题，只有当它暴露新的共性阻塞时才回补底座。

推荐第一个问题：

> **屏幕空间 GTAO 与 ray-traced AO 在不同遮挡尺度、运动和 GPU 成本上的差异是什么？**

它适合作为第一个底座完成后的实验，因为：

- 复用现有 G-Buffer 的 depth/normal；
- compute pass 可以验证新增技术的接入体验；
- RT AO 已存在，可形成真实对照；
- non-RT GPU 也有可展示效果；
- 可以同时比较 artifact、稳定性和成本；
- 不要求先引入新资产系统或复杂多队列调度。

这只是推荐，不是有限底座的组成部分。

---

## 7. 后续每项技术的标准开发模板

每一个新效果都应先写一张实验卡，而不是先开始复制 shader：

### 7.1 核心问题

- 想解决屏幕上的什么现象？
- baseline 是什么？
- 预期在哪些场景改善，在哪些场景失败？

### 7.2 图形学定义

- 输入/输出；
- 坐标空间；
- 物理量与单位；
- 公式、近似和假设；
- 典型 artifact。

### 7.3 Vulkan 映射

- graphics/compute/ray tracing stage；
- image/buffer format 与 usage；
- descriptor 与 shader ABI；
- stage/access/layout；
- 跨帧 history 与 lifetime。

### 7.4 Render Graph 接入

- producer/consumer；
- Pass topology；
- workload-on/off；
- debug view；
- 是否需要新的底座能力。

### 7.5 验证

- 固定 scene/camera/seed/resolution；
- validation；
- 中间资源检查；
- baseline/actual/diff；
- CPU/GPU/VRAM；
- 已覆盖与未覆盖边界。

### 7.6 交付物

- 最小实现；
- 参数说明；
- 对比截图；
- benchmark；
- 已知问题；
- 一篇能解释 trade-off 的 Blog 或技术笔记。

---

## 8. 有限底座的最终退出清单

以下清单按“有限而非生产级”的定义收口。项目级共性能力已经完成；需要额外硬件、发布权限或具体算法需求的事项以明确边界代替虚假完成。

### 构建与正确性

- [x] 当前工作树 Debug/Release 构建成功；
- [x] 新鲜构建出的全部 8 个 CTest 通过；
- [x] shader compile + 25 个 `spirv-val` 通过；
- [x] 固定场景、resize、path switch、scene replacement、shutdown 在本机 Debug 自动化路径中无 validation 报告；
- [x] 当前工作树的 aliasing GPU 路径有 on/off 图像与 VMA allocation 新鲜证据。

### 可观察性

- [x] Inspector 能显示 dependency/layer/lifetime/alias/barrier；
- [x] snapshot/JSON 有稳定格式与测试，自动化导出的 JSON 已实际解析；
- [x] 每个 Pass 录制稳定 Vulkan debug label，便于 RenderDoc/Nsight 定位；
- [x] 中间 signal 能通过现有 debug view 可视化；通用浮点 readback 统计明确推迟到具体研究问题。

### 实验能力

- [x] effect 能真正 workload-off；
- [x] 固定 fixture/camera/temporal sequence/resolution/lighting；
- [x] capture、diff、whole-RenderGraph GPU、per-pass GPU、CPU-observed frame、VMA memory 可记录；
- [x] 输出包含 GPU、driver、RT capability、flags、topology 和 versioned scene preset。

### 边界与传播

- [x] README 明确 Windows/Vulkan 要求、单 graphics queue、whole-image tracking 与实验边界；
- [x] genuine non-RT fallback 明确标为未完整验证；
- [x] 内置小型确定性 fixture 足以承担 smoke/benchmark；中等复杂场景转为具体算法实验的输入，不再阻塞底座完成；
- [x] 本地 v0.3 证据包已产生 Inspector 数据模型、JSON、validation smoke 和 benchmark；远端 Release 尚未创建，因为本轮未获 commit/push/release 授权。

满足后，项目的底座已经足够。没有必要等到：

- 支持所有 Vulkan GPU；
- 没有任何 TODO；
- Render Graph 支持所有资源类型；
- 实现 async compute；
- 编辑器达到商业引擎水平。

---

## 9. 实施结果与后续触发条件

| 状态 | 工作项 | 证据或后续触发条件 |
|---|---|---|
| 已完成 | `m_AliasAccessStates` 与 aliasing runtime 状态 | Debug/Release 构建、GPU A/B、VMA 统计与 sync validation smoke |
| 已完成 | `RenderGraphDebugSnapshot`、JSON、Mermaid | 单元测试与 benchmark JSON 实际解析 |
| 已完成 | Inspector 与本帧 barrier record | Pass/resource/alias/barrier/timing/memory 均由 snapshot 提供 |
| 已完成 | workload-off topology | full 24 pass，minimal 6 pass；关闭效果时没有隐藏 RT/SVGF dispatch |
| 已完成 | whole-graph GPU、per-pass GPU、CPU frame、VMA 指标 | 同一固定自动化运行导出 CSV、JSON 与 metadata |
| 已完成 | CI 显式 `spirv-val` | Windows workflow 对生成模块执行 Vulkan 1.3 validation |
| 研究阶段补充 | 中等复杂度 fixture、更多材质/运动/遮挡场景 | 由 GTAO、反射、GI 等具体问题决定，不建立无目标的场景库 |
| 需要额外硬件 | non-RT 与第二 GPU 家族验证 | 获得对应硬件或可信 CI runner 后执行；当前不得外推 |
| 按需 | subresource tracking | 只有 Bloom、Hi-Z 或 mip-chain 实验真正需要时再实现 |
| 暂不做 | async compute、多队列调度 | 必须先有 profile 证明单队列形成可观瓶颈 |
| 暂不做 | 通用 RHI/完整引擎功能 | 偏离渲染研究平台定位 |

---

## 10. 对项目定位的最终表述

建议今后统一使用下面的项目定位：

> **Chimera Hybrid Renderer 是一个面向学习与实验的 Vulkan 1.3 混合渲染平台，用于实现、观察、比较和验证光栅化、光线追踪与时域滤波技术。项目强调 Render Graph 可解释性、固定输入捕获、GPU 测量和明确的证据边界，而不是追求完整游戏引擎功能。**

这一定义决定了开发优先级：

```text
正确性 > 可观察性 > 可重复性 > 可比较性 > 新效果数量
```

但它也给出了停止造底层的标准：一旦某个新算法能够低摩擦接入、被观察、被比较并被复现，底座就已经完成了它的任务。之后的成长不再来自继续扩大框架，而来自提出更好的图形学问题、设计更可信的实验，并能解释结果与取舍。

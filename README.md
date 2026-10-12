# Chimera Hybrid Renderer

[![Windows CI](https://github.com/CadenXc/HybridRenderer/actions/workflows/windows-ci.yml/badge.svg)](https://github.com/CadenXc/HybridRenderer/actions/workflows/windows-ci.yml)

![Flight Helmet rendered with Chimera's Hybrid path](.github/assets/flight-helmet-hybrid.png)

*Hybrid path showcase: ray-traced diffuse GI, SVGF denoising, TAA, and IBL.*

Chimera is a Windows-only, real-time hybrid rendering project built with
C++20 and Vulkan 1.3. It began as a graduation project and is now being
developed as a learning-oriented renderer for studying rasterization,
hardware ray tracing, render graphs, temporal reconstruction, denoising, and
Vulkan correctness.

> [!IMPORTANT]
> Chimera is an experimental renderer, not a production-ready engine. The
> project has broad feature coverage, but several rendering contracts and
> fallback paths still need dedicated correctness tests. The current priority
> is reproducible, validation-clean rendering before adding more effects.

The repository includes a small distributable glTF scene, so a recursive
clone can build and launch without downloading a large external model.

## Project Status

| Area | Status | Notes |
| --- | --- | --- |
| Forward path | Implemented | Forward shading, TAA, and post-processing are connected. This is the intended baseline path for correctness work. |
| Hybrid path | Experimental | G-buffer rasterization feeds ray-traced shadows/AO, reflections, diffuse GI, optional SVGF, composition, and post-processing. |
| Ray-traced path | Experimental | Depth prepass, ray-traced scene rendering, TAA, and post-processing are connected. Requires the complete RT capability set. |
| Render Graph | Working prototype | Tracks whole-resource RAW/WAR/WAW dependencies, builds topological execution layers, rejects cycles and invalid resource/descriptor contracts, supports transient-image aliasing, and exports a runtime Inspector/JSON snapshot containing lifetimes, dependencies, alias groups, and recorded barriers. Subresource and multi-queue scheduling are not modeled. |
| Scene and assets | Implemented with limitations | Asynchronous model import, glTF/OBJ loading, materials, bindless textures, scene instances, and BLAS/TLAS construction are present. |
| Editor and diagnostics | Implemented | Runtime path switching, effect toggles, debug views, scene controls, frame statistics, per-pass GPU timing, and capability logging. |
| Automated tests and CI | Available | Eight CTest executables cover core scheduling, Render Graph invariants, shader ABI, image comparison, resource identity, asset import, camera math, and benchmark recording. Windows CI builds Release, validates compiled SPIR-V, and runs CTest without requiring a GPU. |
| Non-RT fallback | Not fully validated | Device creation distinguishes base and ray-tracing capabilities, but the complete experience on non-RT hardware is still under development. |

Recent correctness work has centralized per-frame rendering, fixed swapchain
acquire synchronization for the initial transfer clear, propagated resize
events through the active render path, added Render Graph dependency and
contract checks, improved shutdown ordering, hardened ray-tracing resource
lifetimes and alignment, and added explicit device capability checks. These
changes establish a better baseline, but they do not imply that every path,
GPU, or feature combination has been exhaustively validated.

For the current validation scope and the remaining release gates, see the
[v0.1 release checklist](RELEASE_CHECKLIST.md).
The v0.2.0 Hybrid denoising milestone and its evidence boundaries are recorded
in the [v0.2 checklist](V0.2_CHECKLIST.md). The local GPU smoke gates were
exercised on one RTX 5070 Ti; this is not a portability claim. Windows CI
builds and runs CPU-side tests but does not execute the renderer on a cloud GPU.

## Rendering Architecture

```text
Sandbox / ImGui Editor
        |
        v
Application + Scene + ResourceManager
        |
        v
Forward / Hybrid / Ray-Traced RenderPath
        |
        v
Render Graph -> Graphics / Compute / Ray-Tracing Passes
        |
        v
Vulkan Backend -> Command Buffers -> Swapchain / GPU

GLSL -> glslc -> SPIR-V -> Runtime Reflection -> Pipelines
```

The Hybrid path currently follows this high-level data flow:

```text
G-Buffer
   +-> RT shadows + AO --+
   +-> RT reflections ---+-> optional SVGF -> composition -> post-process
   +-> RT diffuse GI ----+
```

Key source locations:

- `Chimera/src/core` — application lifecycle, windowing, input, layers, and tasks
- `Chimera/src/Renderer/Backend` — Vulkan instance/device/swapchain, resources, descriptors, shaders, and pipelines
- `Chimera/src/Renderer/Graph` — Render Graph resources, compilation, execution contexts, and barriers
- `Chimera/src/Renderer/Pipelines` — Forward, Hybrid, and Ray-Traced paths
- `Chimera/src/Renderer/Passes` — graphics, compute, post-process, and ray-tracing passes
- `Chimera/src/Renderer/Resources` — renderer-facing resource management
- `Chimera/src/Scene` — scenes, models, cameras, lights, and acceleration structures
- `Chimera/shaders` — GLSL graphics, compute, and ray-tracing shaders
- `Sandbox/src/editor` — ImGui editor and runtime controls

## Requirements

- Windows 10 or Windows 11, 64-bit
- CMake 3.24 or newer
- Visual Studio 2022 or Visual Studio 2026 with the C++ desktop workload
- A Vulkan SDK that provides `Vulkan::Vulkan` and `Vulkan::glslc`
- A Vulkan 1.3-capable GPU and driver

The base renderer currently checks these features at startup:

- sampler anisotropy and 64-bit shader integers
- buffer device address
- descriptor indexing and the bindless descriptor features used by Chimera
- scalar block layout and host query reset
- dynamic rendering, synchronization2, and shader demote-to-helper invocation

The Hybrid and Ray-Traced paths additionally require the ray-tracing pipeline,
acceleration structure, ray query, deferred host operations, and related
descriptor update-after-bind support. The application prints a capability
matrix during startup and stops when required base features are missing.

## Build

Clone the repository together with its pinned dependencies:

```powershell
git clone --recursive https://github.com/CadenXc/HybridRenderer.git
cd HybridRenderer
```

If the repository was cloned without `--recursive`:

```powershell
git submodule sync --recursive
git submodule update --init --recursive --checkout
```

### Visual Studio 2022

Configure the build tree, then compile the Debug configuration:

```powershell
cmake --preset vs2022
cmake --build --preset vs2022-debug
```

For Release:

```powershell
cmake --build --preset vs2022-release
```

The generated solution is `build/vs2022/HybridRenderer.sln`. The Debug
executable is normally written to:

```text
build/vs2022/Sandbox/Debug/Sandbox.exe
```

### Visual Studio 2026

Equivalent presets are available for Visual Studio 2026:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

Use `vs2026-release` for the Release configuration.

The configure command generates the selected build tree and Visual Studio
solution. The build command compiles one configuration from that tree; they
are two distinct steps.

### Tests

After building, run the CTest suite with the same configuration:

```powershell
ctest --test-dir build/vs2022 -C Debug --output-on-failure
```

For Visual Studio 2026 or Release, replace the build directory and
configuration accordingly, for example:

```powershell
ctest --test-dir build/vs2026 -C Release --output-on-failure
```

The eight test executables exercise CPU-side contracts and shader compilation
inputs. They do not replace launching `Sandbox` with Vulkan validation enabled
or comparing deterministic captures on a real GPU.

The editor's `Render Graph Inspector` shows the compiled pass/layer/dependency
model, logical-resource lifetimes, transient alias groups, VMA allocation
counts, and the barriers actually recorded during the previous frame. It can
export the same snapshot as JSON or copy the Mermaid graph. The pass layers are
logical ordering groups inside one graphics command buffer; they are not
asynchronous compute submissions.

For a GPU smoke check on Visual Studio 2026 Debug, run from the executable
directory so assets and shaders resolve correctly:

```powershell
Push-Location build/vs2026/Sandbox/Debug
$env:VK_VALIDATION_VALIDATE_SYNC = "true"
.\Sandbox.exe --render-path-smoke
Pop-Location
```

Inspect the new `render-path-smoke-results/run-*/result.txt` for `PASS` and
the console for validation messages; the process exits nonzero on smoke-test
failure. This check switches through Forward,
Hybrid, and Ray Tracing, verifies visible scene pixels in each capture, then
resizes the window and verifies that the new capture matches the swapchain
extent. It exercises the installed GPU and driver, but the small Box scene
does not establish lighting quality or portability to other GPUs.

For an aliasing A/B run, append `--disable-image-aliasing` to the same smoke
command. With identical scene, camera, flags, and build, compare the generated
PNG and the Inspector's physical-image/VMA-allocation counts. This switch is a
validation tool: it changes physical allocation reuse, not logical resources
or shader inputs.

To exercise Hybrid's SVGF modes on the same GPU, run one of
`.\Sandbox.exe --svgf-spatial-only-smoke`,
`.\Sandbox.exe --svgf-temporal-only-smoke`, or
`.\Sandbox.exe --svgf-temporal-spatial-smoke` from that directory. Each reuses
the render-path capture sequence and checks that Hybrid builds the expected
spatial and temporal outputs. This verifies graph construction and GPU
execution, not the denoiser's visual quality.

`.\Sandbox.exe --svgf-toggle-smoke` starts with both filters enabled, then
switches Hybrid to spatial-only, temporal-only, and back to both without
restarting the process. It captures each mode and checks that the rebuilt
RenderGraph contains only the expected SVGF resources. The result also reports
the mean absolute red-channel high-frequency residual on a fixed, flat region
of the Box front face (1600x900 default capture, pixels x=635..784,
y=710..849). Temporal modes warm up for 32 frames before measurement. The
smoke then invalidates SVGF history and captures its first frame and a
recovered frame after another 32 frames. Finally, it uses `Frame Scene` to
make a camera cut and captures that first frame and its recovery. The camera
captures use a second fixed region of the enlarged Box face. It then resizes
the Hybrid swapchain to 1280x720, captures the first frame with old history
unavailable and a frame after 32 warm-up frames, and restores the original
size. After history warms up again, it replaces the scene and reloads the Box,
capturing the first non-empty frame and its recovery, before switching to Ray
Traced for the separate resize check. Inspect `hybrid-resized-first.png`,
`hybrid-resized-recovered.png`, `hybrid-scene-first.png`, and
`hybrid-scene-recovered.png` alongside their residuals in `result.txt`.
Lower residuals
mean less local pixel variation in these regions, but do not establish overall
denoising quality, motion stability, or preservation of detail.

`.\Sandbox.exe --render-path-texture-smoke` uses the bundled
`TextureCoordinateTest.glb` instead of the Box. It frames the front-facing
XY test card, lights that side, captures all three paths with temporal and
spatial SVGF enabled for Hybrid, and checks that each capture retains the
yellow, orange, blue, and green textured quadrants. This catches a dark or
missing-material image that a generic "visible pixels" check would accept;
it is still a static texture test, not a reflection or GI quality reference.

`.\Sandbox.exe --hybrid-multi-object-smoke` combines the bundled Box with a
horizontal texture card, makes the card glossy for this test only, enables
RT shadow/AO/reflection/GI and temporal-plus-spatial SVGF, and captures still
and moving final, shadow, AO, reflection, and GI display modes. Its
`hybrid-multi-object-results/run-*/result.txt` records the GPU, raw Vulkan
driver version, camera, flags, resolution, entity transforms, and image paths.
Inspect the images: a `PASS` checks capture dimensions, visible final color,
and changed final pixels, not physical lighting accuracy or absence of
ghosting.

`.\Sandbox.exe --hybrid-quality-smoke` uses the same two-object fixture but
adds matched still captures with SVGF on and off. It records Box flat-face
high-frequency residuals, checks that denoising reduces that residual, checks
that the reflection's broad floor color is not tinted by the receiver's
texture, and saves amplified difference images. The moving captures allow a
visual check of edge detail and trails. A passing metric is not proof of
perceptual quality at other camera speeds, lighting, or materials.

`.\Sandbox.exe --hybrid-benchmark-smoke` benchmarks the bundled Box scene
twice at the same camera and 1600x900 resolution: first with RT shadow/AO,
reflection, GI, and temporal-plus-spatial SVGF, then with only direct light
enabled. Each profile has 60 GPU-timestamp warm-up samples and 180 captured
samples. The run writes `full.csv`, `minimal.csv`, and a `result.txt` containing
the GPU, raw Vulkan driver version, render flags, and capture settings under
`hybrid-benchmark-results/run-*`. Each CSV records per-pass GPU time, the whole
RenderGraph GPU timestamp interval, CPU-observed frame interval, actual pass
topology, and RenderGraph VMA allocation count/bytes. The minimal profile uses
workload-off topology: RT and SVGF passes are removed and neutral clear passes
provide the resources required by Composition. CPU frame interval includes the
application loop and is not a pure CPU command-recording measurement.

For temporal-history behavior on the same GPU, run
`.\Sandbox.exe --taa-disocclusion-smoke` in that executable directory. Its
`taa-smoke-results/run-*/result.txt` checks stable history, camera-motion
disocclusion, rejection on the first resized frame, and history recovery. It
then switches from Hybrid to Forward and checks that the new path rejects the
old history before accumulating its own. Finally it replaces the scene,
reloads the embedded Box, checks that TAA history resets and recovers, then
repeats the reset/recovery check after a `Frame Scene` camera cut.

## Run and Explore

`Sandbox` starts with the embedded Box glTF smoke-test asset and selects the
Hybrid path. The editor can switch between Forward, Hybrid, and Ray Tracing at
runtime.

Camera controls:

| Input | Action |
| --- | --- |
| `W`, `A`, `S`, `D` | Move the camera focal point |
| `Q`, `E` | Move down or up |
| `Left Shift` | Increase movement speed |
| `Alt` + left mouse | Rotate |
| `Alt` + middle mouse | Pan |
| `Alt` + right mouse | Zoom |
| Mouse wheel | Zoom |

The control panel exposes:

- render-path selection and intermediate-buffer debug views
- ray-traced shadows, AO, reflections, and diffuse GI toggles
- SVGF temporal/spatial filtering and TAA controls
- light, exposure, ambient, IBL, and emissive settings
- model/HDR discovery, scene hierarchy, and transform editing
- frame statistics, per-pass GPU timestamps, and Render Graph Mermaid export
- Render Graph Inspector with dependency, lifetime, alias, barrier, JSON, and
  VMA allocation diagnostics

Feature toggles are useful for investigation, but not every combination is a
validated rendering configuration yet.

The current Hybrid quality baseline uses one RTX 5070 Ti and a small bundled
two-object fixture. In that setup, SVGF reduces noise on a flat Box face and
preserves the textured card's broad colors. Reflection edges remain visibly
soft after filtering; moving-frame captures do not rule out subtle ghosting.
RT effect toggles rebuild Hybrid's workload topology: disabled shadow/AO,
reflection, and GI passes are replaced by neutral clear resources instead of
leaving hidden ray-tracing dispatches in the benchmark. Other GPUs, genuine
non-RT hardware, larger scenes, and difficult disocclusions remain unverified.

## Assets

The default asset is the Khronos glTF Sample Assets `Box`, created by Cesium
and distributed under CC BY 4.0. Its attribution and license are preserved in
`Sandbox/assets/models/smoke_test`.

The showcase image uses the
[Flight Helmet](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/FlightHelmet)
sample from Khronos glTF Sample Assets. Its model files are released under
CC0 1.0. The model is used locally for the screenshot and is not bundled with
this repository.

Larger scenes such as Sponza are intentionally not bundled. Additional models
can be placed under `Sandbox/assets/models`, and HDR environments under
`Sandbox/assets/textures/hdr`, for discovery by the editor. Verify the license
of every asset before redistributing it with the project.

## Dependencies

Dependencies are pinned as Git submodules:

- [Vulkan](https://www.vulkan.org/) and [Volk](https://github.com/zeux/volk)
- [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator)
- [GLFW](https://github.com/glfw/glfw), [GLM](https://github.com/g-truc/glm), and [Dear ImGui](https://github.com/ocornut/imgui)
- [Assimp](https://github.com/assimp/assimp), [cgltf](https://github.com/jkuhlmann/cgltf), and [stb](https://github.com/nothings/stb)
- [SPIRV-Reflect](https://github.com/KhronosGroup/SPIRV-Reflect)
- [spdlog](https://github.com/gabime/spdlog)

Each dependency remains subject to its own license.

## Known Limitations and Roadmap

The finite v0.3 foundation is locally implemented: Render Graph decisions can
be inspected and exported, effect toggles can remove their GPU workloads, and
fixed-input automation records captures, topology, GPU/CPU timing, and VMA
allocation metrics. `LIMITED_FOUNDATION_ROADMAP.md` records the implementation
evidence and its limits.

The next development phase is research-driven rather than infrastructure-
driven. The proposed first vertical slice compares screen-space GTAO with the
existing ray-traced AO using fixed camera, scene, quality, timing, and artifact
evidence. Foundation work should resume only when such an experiment exposes a
concrete shared blocker.

Known boundaries remain:

1. GPU smoke and benchmark evidence currently comes from one RTX 5070 Ti;
   genuine non-RT hardware and a second GPU family remain unverified.
2. Render Graph synchronization tracks whole images, not individual mip or
   array subresources.
3. Execution layers express dependencies but are submitted through one
   graphics queue; they are not asynchronous compute scheduling.
4. The bundled Box is a deterministic fixture, not a representative quality
   or performance scene. Each research slice must add the smallest scene set
   needed for its question.
5. RenderDoc/Nsight captures are still needed before making claims about
   sustained descriptor, acceleration-structure, or frame-overlap behavior.

The long-term goal is an observable and verifiable Vulkan hybrid renderer:
one where resource lifetimes, barriers, history, capabilities, and GPU timings
can be inspected rather than inferred from a final image alone.

## Submodule Troubleshooting

Inspect the pinned dependency state with:

```powershell
git submodule status --recursive
```

- A leading `-` means the submodule is not initialized.
- A leading `+` means its checkout differs from the commit recorded by this repository.
- No prefix means it is at the recorded commit.

Restore the recorded revisions with:

```powershell
git submodule sync --recursive
git submodule update --init --recursive --checkout
```

Avoid `git submodule update --remote` when reproducing the project: it can move
dependencies beyond the commits tested by this repository. Using `--force`
can discard local dependency changes, so back them up before choosing it.

## Acknowledgements

The application/layer structure was influenced by
[Walnut](https://github.com/TheCherno/Walnut), and the exploration of hybrid
rendering was influenced by
[VulkanHybridRenderer](https://github.com/Ipotrick/VulkanHybridRenderer).
These are architectural and learning references; Chimera is an independent
project.

## License

Chimera is available under the [MIT License](LICENSE).
Bundled assets and third-party dependencies retain their own licenses.

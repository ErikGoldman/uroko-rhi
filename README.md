# Uroko RHI

A bindless-first rendering interface in [Rattle](https://github.com/anthropics/rattle), with a Vulkan backend and a
frame graph that is proved free of hazards. [SPEC.md](SPEC.md) has the design, the synchronization model and what is and
isn't proved.

## What is proved

If Vulkan does what our formal model of it says, and each pass touches only what it declared, then in every frame:

- no two accesses to a buffer or an image are a data race, between passes, queues, frames or the GPU and the CPU;
- every access and layout transition finds the image in the right layout;
- every wait on a timeline is for something already submitted;
- a stale handle never reaches a live resource, and nothing is freed or reused while the GPU may use it.

The model covers the part of Vulkan's synchronization that the backend uses, and quotes the specification for its rules.
It's tested against Khronos's validation layer, not proved to match Vulkan. The C shim that calls Vulkan, the driver, the
shader compiler and Rattle itself are trusted. SPEC.md lists
[everything that is assumed](SPEC.md#proof-obligations).

## What a frame looks like

```rust
let gpu = Arc::new(Gpu::new(Vulkan::open(&OpenOptions::DEFAULT)?)?);
let mut frames = Frames::new(gpu.clone(), 2, STAGING_BYTES)?;

// Each pass says what it uses. The planner orders the passes on their queues, and gives the barriers and waits.
let passes = [
    Pass { queue: QueueKind::AsyncCompute, uses: vec![Use { resource: particles, access: Access::ShaderWrite(Stages::COMPUTE) }] },
    Pass { queue: QueueKind::Graphics, uses: vec![Use { resource: particles, access: Access::ShaderRead(Stages::VERTEX) }, target] },
];

// On one thread:
frames.run(&passes, &mut recorder)?;

// Or on the engine's own threads, with up to 8 passes in each list:
let (groups, outline) = frames.begin(&passes, 8)?;
let recorded = jobs.map(groups, |group| group.record(&mut Recorder::new()));
frames.submit(outline, recorded)?;

frames.next()?;
```

- **Resources** are made on any thread by `Gpu`, and named by handles that go stale once they are destroyed. A texture's
  or sampler's index is also its place in the bindless tables, which shaders reach by `import bindless`
  ([bindless.slang](rattle/shaders/bindless.slang)). Buffers are reached by `Gpu::buffer_address`.
- **Memory that the CPU maps** is written and read through `Frames::write_buffer` and `read_buffer`, which refuse while
  the GPU may use it. `upload_buffer` and `upload_texture` fill everything else, and give an `UploadTicket`.
- **What is loaded once and then only read**, like most textures and meshes, needn't be listed by every pass that reads
  it. List it once, whole, as `Access::ShaderRead(Stages::ALL)`, and then call `Frames::settle`. From then on every
  graphics pass may read it in shaders, and it takes no time in any frame. `Frames::unsettle` undoes that, before
  something writes it again. The theorems hold as if each of those passes had listed it.
- **Pipelines** have a handle at once, and compile on whichever thread calls `compile_graphics` or `compile_compute`.
  `graphics_or` gives a fallback until then. `UsedPipelines` lists what to compile before a level starts.
- **What a device can do** beyond the hardware floor is in `Capabilities`. `Backend::adapters` lists the GPUs.

- **Windows** come from the `window` crate, which gives keys, text, the mouse and focus as `Event`s.

`example/` is a small engine: streamed textures, a shadow map, depth, a compute pass, a window to
fly around in, and a check of the picture without one. `features/` uses each kind of texture and pipeline once, and
`gpu_driven/` draws what the GPU chooses.

## Using it in an engine

[example/](example) is a Bazel module of its own that depends on this one as an engine would, so start from its
`MODULE.bazel`, `.bazelrc` and `BUILD.bazel`. From another repository, use `git_override` with
`strip_prefix = "rattle"` in place of `local_path_override`. Rattle's checkout goes in the engine's own `user.bazelrc`,
as below.

```sh
cd example
bazel run -c opt //:example -- window               # on this machine's Vulkan driver
bazel run -c opt --config=wsl //:example -- window  # on a GPU of the Windows host, from WSL
bazel test //:example_test                          # draws without a window, and checks the picture
```

- `slang_shader` in `@uroko_rhi//bazel:shaders.bzl` compiles shaders, and `vulkan_test` and `wsl_gpu_test` in
  `vulkan_test.bzl` run a program under validation.
- From WSL, a program reaches the Windows GPUs through `@uroko_rhi//wsl_gpu:run`, which `--config=wsl` puts in front of
  it. `RHI_ADAPTER` picks one of several.
- The theorems hold for what the passes declare. If a shader touches something that its pass doesn't list, nothing
  notices, since bindless shaders don't show what they use.
- A `Recorder` has to prove that it goes on with the list that it was given. That is automatic, except that a loop which
  records needs one line in `proofs/Invariants.antt`. The example [has one](example/proofs/Invariants.antt).

## What it costs

[example/comparison/plain_vulkan.c](example/comparison/plain_vulkan.c) draws the example's frame by hand, with every
barrier known in advance. `compare` runs both in turns, checks that their pictures are the same to the last bit, and
prints what a frame costs the CPU. `render` ends with the submission, and `go on` includes waiting for the GPU.

```sh
cd example
bazel run -c opt --config=wsl //:compare                         # 1,024 boxes, each drawn twice, and 256 textures
bazel run -c opt --config=wsl //:compare -- 8192 256 500 3       # BOXES TEXTURES FRAMES ROUNDS
```

In microseconds, on two GPUs through Mesa's Vulkan on Direct3D 12, from WSL:

| | Boxes | `render`, RHI | `render`, plain | Whole frame, RHI | Whole frame, plain |
|---|---|---|---|---|---|
| GPU 0 | 1,024 | 465 | 445 | 588 | 564 |
| GPU 0 | 8,192 | 2,408 | 2,366 | 2,656 | 2,599 |
| GPU 1 | 1,024 | 233 | 214 | 824 | 819 |
| GPU 1 | 8,192 | 1,182 | 1,140 | 1,879 | 1,865 |

That driver does more work for each call than a GPU's own would, so there the RHI's share would be larger.

## Crates

| Crate | Contents |
|---|---|
| `rhi` | The interface, handles and slot tables, and the deletion queue |
| `rhi_framegraph` | The planner, the frame loop, uploads and surfaces |
| `rhi_model` | The synchronization model, its checker and its theorems |
| `rhi_semantics` | What the interface's accesses and barriers mean in the model |
| `vulkan_model` | A formal model of the Vulkan that the backend uses, from the specification's text |
| `guarantees` | The theorems about what Vulkan does with every frame |
| `rhi_vulkan`, `vk_shim` | The Vulkan backend, and the C that calls Vulkan |
| `rhi_null` | A backend without a GPU, which runs each submission through the checker |
| `window`, `window_shim` | A window to draw to, and its input |
| `differential` | Compares the checker with Khronos's validation on random streams |

## Building

You need x86-64 Linux with AVX2, the X11 development headers (`xorg-dev` on Debian and Ubuntu), Bazelisk installed as
`bazel`, and a checkout of Rattle at commit
`3237c1496bb7566637d2bacf51c67d8c984d4e56` with its compiler at `rattle/build/rattle`. Bootstrapping that compiler takes
hours. [The CI workflow](.github/workflows/ci.yml) shows how to fetch a community build and check its hash instead.

Name the checkout's `rattle` folder in `rattle/user.bazelrc`, which Git ignores:

```
common --override_module=rattle=/path/to/checkout/rattle
```

Then, from `rattle/`:

```sh
bazel test //...            # proves every crate, and runs the tests that need no GPU
bazel test //:vulkan_tests  # runs the rest on whatever Vulkan driver there is, under Khronos's validation
bazel test //wsl_gpu:adapter_0  # the same on the first GPU of a Windows host, from WSL
bazel run //rhi_framegraph:rhi_framegraph.dev  # rechecks one crate's proofs as you edit it
```

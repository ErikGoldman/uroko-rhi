# Extensible RHI v0 spec

Dec 21, 2026 · @Erik

## Goals and scope

v0 is a bindless-first, explicit RHI written in Rattle: a Vulkan backend for desktop, with a barrier planner proved hazard-free against a formal model of a narrow Vulkan subset.

**Goals**

- **Thin and explicit.** No automatic resource-state tracking in the RHI. Barriers come from the frame graph’s planner, not from the driver or a tracking layer.
- **Extensible.** A new backend is a new crate. The renderer and frame graph do not change.
- **Built for threads.** Any thread can create resources or record commands. No global lock on a hot path.
- **Async by default.** Uploads, pipeline compilation and async compute overlap with rendering, synchronized by timeline semaphores.
- **Verifiable.** The properties in the proof obligations section are stated against the model in this spec, so they can be proved rather than only tested.

**Non-goals for v0**

- Any platform other than x86-64 Linux, and any graphics API other than Vulkan. The interface stays portable so that one could be added (see Keeping the interface portable).
- Subpasses, `VkEvent`, sparse resources, multi-GPU and transient memory aliasing.
- Mesh shaders, ray tracing and work graphs. They arrive later behind capability flags.
- Proofs about the shader memory model (atomics and scopes inside shaders).

**Hardware floor**

v0 runs on x86-64 Linux only, including Steam Deck. It requires Vulkan 1.3 with these features:

- Descriptor indexing, with update-after-bind, update-unused-while-pending and non-uniform indexing
- Synchronization2
- Dynamic rendering
- Timeline semaphores
- Buffer device address
- Draw indirect count (`drawIndirectCount`), which is optional in Vulkan 1.3
- Of the older optional features: 64-bit integers, storage writes in vertex and fragment shaders, storage images without a declared format, cube arrays, independent blending and a first instance in indirect draws

v0 checks the device against this list at startup. A device below it fails with a clear error naming the missing feature.

**Language and proofs.** The RHI, frame graph and model are written and proved in Rattle, so the proofs cover the code that ships. Proofs sit in each crate’s `specs/` and `proofs/` folders. The engine’s main program is also Rattle, because Rattle must build a program unproved if foreign code calls into it.

**What a proof covers.** Vulkan is foreign code. Rattle can still give a *verdict* on the program, but it takes the contract of every C function as an assumption. No theorem covers the final executable once it includes foreign code.

## Architecture and crate layout

The engine talks to the GPU through five layers. The two in the middle, the planner and the `rhi` core, carry the proofs; everything below them is swappable or trusted.

*Diagram: The proved planner and RHI core sit above swappable backends (RHI architecture · 5 layers, 2 backends)*

+ Renderer · Rendering features: materials, shadows, post-processing
+ Frame graph and barrier planner · Orders passes, assigns queues, emits barriers and timeline waits · Proved against the formal model: B1, B2, Q1
+ rhi crate · Abstract types, Backend trait, handles, bindless tables, deletion queue · Proved: H1 to H3, D1, F1, F2
+ rhi-vulkan · Rattle, calling Vulkan through a small C shim
+ rhi-null · Records streams
+ Driver and GPU · Trusted: outside the proofs
+ rhi-model · Checks HF in CI
+ Renderer → Frame graph and barrier planner
+ Frame graph and barrier planner → rhi crate
+ rhi crate → rhi-vulkan
+ rhi crate → rhi-null
+ rhi-vulkan → Driver and GPU
+ rhi-null → rhi-model

Calls run downward. Only `rhi-null` feeds the model checker; the Vulkan backend talks to a real driver.

| Crate | Contents | Depends on |
| --- | --- | --- |
| `rhi` | Abstract types, `Backend` trait, handles, slot tables, deletion queue | No backend crate |
| `rhi-framegraph` | Frame graph, barrier planner, queue assignment | `rhi`, `rhi-model`, `rhi-semantics` |
| `rhi-vulkan` | Vulkan backend | `rhi`, `rhi-model`, `rhi-semantics`, `vk-shim` |
| `rhi-null` | Recording backend for tests and CI | `rhi`, `rhi-model`, `rhi-semantics` |
| `rhi-semantics` | What each abstract `Access` and `Barrier` means in the model | `rhi`, `rhi-model` |
| `rhi-model` | Formal sync model and executable hazard checker | Nothing |
| `vulkan-model` | Formal model of the Vulkan that the backend uses, from the specification’s text; no code | Nothing |
| `guarantees` | The theorems about what Vulkan does with a frame, as far as it does what `vulkan-model` says; no code | `rhi-framegraph`, `rhi-vulkan` and the two models |
| `vk-shim` | Small C library that calls Vulkan; trusted, not proved | Vulkan, Vulkan Memory Allocator |
| `window-shim` | Small C library that opens a window and queues its events, such as keys and the mouse; trusted, not proved | A windowing library |

All crates are Rattle except `vk-shim` and `window-shim`. Only the engine’s main program depends on `window-shim`.

## Core RHI interface

The public interface uses only the RHI’s own types. No `Vk*` type appears in the `rhi` crate, so nothing above it depends on Vulkan.

**Objects**

| Object | Role | Notes |
| --- | --- | --- |
| `Instance`, `Adapter` | Enumerate GPUs and report `Capabilities` | Capabilities include limits, optional features and the hardware-floor check |
| `Device` | Creates and destroys every resource | `Send + Sync`; one per GPU |
| `Queue` | Accepts submissions | Kinds: `Graphics`, `AsyncCompute`, `Transfer` |
| `CommandPool` | Owns command memory | One per thread per frame in flight; never shared |
| `CommandList` | Records commands | `Send`, not `Sync`; recording takes `&mut self` |
| `Buffer`, `Texture`, `Sampler` | GPU resources. A texture is flat, a cube or a volume, with mips, layers and samples | Referred to by `Handle<T>`; textures and samplers also have a bindless index |
| `GraphicsPipeline`, `ComputePipeline` | Compiled shader state | Created asynchronously (see Threading) |
| `Timeline` | A monotonic GPU counter | Vulkan timeline semaphore |
| `Surface` | Presents to a window | Created from a `NativeWindow`; owns the swapchain (see Window surfaces) |

**One pipeline layout for everything.** Every pipeline uses the same layout: the bindless tables plus 128 bytes of push constants, the guaranteed Vulkan minimum. Shaders get per-draw data by indexing buffers with an ID from the push constants. Buffers are reached by device address.

**Commands**

```rust
impl CommandList {
    fn begin_rendering(&mut self, desc: &RenderingDesc); // attachments + load/store ops
    fn end_rendering(&mut self);
    fn set_graphics_pipeline(&mut self, p: Handle<GraphicsPipeline>);
    fn set_compute_pipeline(&mut self, p: Handle<ComputePipeline>);
    fn set_index_buffer(&mut self, indices: BufferRange, format: IndexFormat);
    fn push_constants(&mut self, bytes: &[u8]);           // <= 128 bytes, which the caller proves
    fn set_viewport(&mut self, viewport: &Viewport);
    fn set_scissor(&mut self, scissor: &Scissor);
    fn draw(&mut self, vertices: Range<u32>, instances: Range<u32>);
    fn draw_indexed(&mut self, indices: Range<u32>, base: i32, instances: Range<u32>);
    fn draw_indexed_indirect_count(&mut self, args: BufferRange, count: BufferRange, max: u32);
    fn dispatch(&mut self, groups: [u32; 3]);
    fn dispatch_indirect(&mut self, args: BufferRange);
    fn copy_buffer(&mut self, src: BufferRange, dst: BufferRange);
    fn copy_buffer_to_texture(&mut self, src: BufferRange, dst: &TextureRegion);
    fn copy_texture_to_buffer(&mut self, src: &TextureRegion, dst: BufferRange);
    fn barrier(&mut self, barriers: &[Barrier]);
    fn declare_shader_access(&mut self, uses: &[Use]);    // emits nothing; see below
}
```

**Barriers are abstract.** A barrier names a resource range and two `Access` values. Each backend lowers them to its own form.

```rust
struct Barrier { resource: ResourceRange, before: Access, after: Access, is_waited_for: bool }

enum Access {
    Undefined,            // contents may be discarded
    RenderTarget(LoadOp), DepthWrite(LoadOp), // read the old contents only with Load
    DepthRead,
    ShaderRead(Stages),   // sampled or storage read, in the given stages
    ShaderWrite(Stages),  // storage write
    ShaderReadWrite(Stages), // storage read and write in one pass
    IndexRead, IndirectArgs, CopySrc, CopyDst, Present,
    HostRead,             // CPU reads a readback buffer
}
```

`is_waited_for` says that a semaphore, or the start of the submission, has already ordered everything before. The barrier then names every stage as its source and no access, since the earlier work may have been in stages that this queue doesn't have, which Vulkan forbids naming.

**Uses are checked.** The planner refuses a pass whose queue can't make an access, one that uses a resource in a way that it wasn't made for, and one that reads what nothing wrote. It leaves everything as it was, so the frame can be tried again.

**Shader accesses are declared.** Bindless shaders can reach any resource, so a draw or a dispatch doesn’t show what it touches. The frame graph passes each pass’s declared accesses to `declare_shader_access`, and `rhi-null` puts them in the stream that the model checks. The Vulkan backend ignores them. An access that a pass doesn’t declare is outside every proof, so debug builds rely on Khronos validation to find those.

**Settled resources aren't declared.** Most textures and meshes are loaded once and then only read, and an engine has thousands of them. If each pass declared all that its shaders may reach, planning would take longer than recording. So once a pass on the graphics queue has read a whole resource as `ShaderRead(Stages::ALL)`, `Frames::settle` lets every later graphics pass read it in shaders without declaring it, and it takes no time in any frame. A read after such a read needs no barrier and no wait, so nothing is lost: the plan is the one that there would be if each graphics pass had declared the read. `plan_seen` in `rhi_framegraph/lemmas/Settled.antt` proves that, and so every theorem about frames holds with those reads added (`reading` in `specs/Settling.antt`). A pass that does declare a settled resource is refused, and so are the CPU's accesses, until `Frames::unsettle`. The next use then waits for the graphics queue's last submission, which may have read it.

Renderer code does not write barriers. The frame graph’s planner emits them. `CommandList::barrier` stays public for tools and tests.

**Submission**

```rust
queue.submit(Submit {
    lists: &[list_a, list_b],
    wait:   &[(timeline_x, 41, Stages::COMPUTE)], // wait for value 41 before compute work starts
    signal: &[(frame_timeline, 1207)],
});
```

A submission’s waits and signals are timeline values only. Binary semaphores are used internally for swapchain acquire and present.

**Window surfaces**

```rust
struct NativeWindow { system: WindowSystem, display: u64, window: u64 } // Wayland or X11

impl Surface {
    fn acquire(&mut self) -> Result<SurfaceTexture, SurfaceError>; // OutOfDate or Lost
    fn present(&mut self, texture: SurfaceTexture) -> Result<(), SurfaceError>;
    fn resize(&mut self, extent: [u32; 2]);
}
```

- `window-shim` supplies the `NativeWindow` and is polled for events. It never calls back into Rattle.
- `OutOfDate` is answered by `resize`, and `Lost` by creating a new `Surface`. Neither is fatal.
- The frame graph imports the `SurfaceTexture` with contents `Undefined`, and leaves it in `Present`.
- `rhi-null` implements `Surface` without a window, and can be told to return either error.

## Threading and async design

The RHI owns no worker threads. It is safe to call from the engine’s job system, and Rattle’s type system enforces each object’s threading rules rather than leaving them to documentation.

**Thread-safety by object**

| Object | Rule | Mechanism |
| --- | --- | --- |
| `Device` (create and destroy) | Any thread, concurrently | One short mutex per slot table, never held while recording. A mutex is far easier to prove correct than a lock-free allocator |
| `CommandPool` | One thread at a time | Owned by a per-thread, per-frame slot; `Send`, not `Sync` |
| `CommandList` | One thread at a time while recording | `&mut self` on every command; `Send`, so a finished list can move to the submit thread |
| `Queue` | One submitter at a time | Wrapped in a mutex held only for the submit call; submits are batched once per frame per queue |
| Bindless tables | Writes from any thread | Update-after-bind descriptors; a slot is written before its handle is returned |

**Frames in flight.** v0 uses 2 frames in flight, configurable to 3. Each frame slot owns its command pools, an upload ring region and a deletion queue. A frame timeline counts finished frames. Before frame *F* reuses a slot, the CPU waits until the frame timeline reaches *F* − *N*, where *N* is the number of frames in flight.

**Parallel recording.** `Frames::begin` plans the frame and splits it into groups of passes, each with a command list and a pool of its own. The engine's job system records each group on whatever thread it likes, and gives them all to `Frames::submit`, which puts them back in graph order. So the RHI needs to know nothing of the job system. Barriers between groups are planned up front, so no thread waits on another while recording. The timelines count on a frame that was begun, so its `Outline` is linear: Rattle refuses a program that could drop it without a submission.

**Queues and async compute.** The planner assigns each pass to a queue. A dependency between passes on different queues becomes a timeline signal on one queue and a wait on the other. v0 uses concurrent sharing between queue families, so no ownership transfers are needed. This costs some performance on some GPUs and is revisited in v1.

**Async uploads.** Uploads go through staging memory and the transfer queue. Each frame slot has a staging buffer of its own, which a ring allocator hands out, since the model treats a buffer as a whole: the CPU then never writes a buffer that a frame in flight reads. An upload is a pass like any other, so the planner orders it. `upload_texture` returns at once with a `Handle<Texture>` and an `UploadTicket` holding the timeline value at which the copy completes. The renderer can poll the ticket each frame, or `await` it: `Frames::next` wakes the future once the transfer timeline has passed the value. The slot’s descriptor is written once, for the real texture, and is never swapped: in-flight frames may be using it, and Vulkan forbids updating a descriptor that a pending command buffer uses. Instead the renderer calls `ticket.texture_or(placeholder)` as it writes each frame’s material data, which gives the placeholder’s handle until the copy completes. The first graphics submission to use the real texture still waits on the ticket’s timeline value. That wait doesn’t block, since the value has passed, but it is what makes the copy visible to the graphics queue.

**Async pipeline compilation.** `create_graphics_pipeline` returns a handle immediately and compiles on the job system, using a pipeline cache persisted to disk. A draw with a pipeline that isn’t ready is skipped or replaced by a fallback pipeline the renderer chooses, so a new pipeline never stalls a frame. To limit skipped draws, pipelines a level is likely to need are precached at load time, from the materials it references and a list recorded in earlier runs (`UsedPipelines`). A pipeline that is destroyed while a thread compiles it is freed once that thread is done.

**The CPU's own accesses.** `Frames::write_buffer` and `read_buffer` ask the planner first. It refuses while a frame may still use the buffer and, once the GPU has written it, until a pass has used it as `HostRead` and the CPU has waited for that. `rhi` leaves the raw access to the backends, and nothing above the frame loop should call it.

**Deferred destruction.** Dropping or destroying a handle never frees the resource at once. It goes into the current frame’s deletion queue and is freed, and its bindless slot recycled, only after every timeline has passed the value recorded for it.

With bindless access the RHI can’t see which submissions use a resource, since shaders may read its index or address from any buffer. So it doesn’t try to track them. For every timeline, it records the highest value that any submission has been assigned to signal, including those of the frame being recorded. This may keep a resource for slightly longer than needed, but is never too early. In return, the renderer must not leave a destroyed resource’s index or address where a later frame’s shaders will use it.

## Resource lifetime, handles and bindless heap

Every resource is a generational handle, and for textures and samplers that handle’s index is also its slot in the bindless table. One allocator therefore governs both CPU-side lookup and GPU-side access.

**Handles**

```rust
struct Handle<T> { index: u32, generation: u32, _t: PhantomData<T> }
```

- Lookup checks that the slot’s generation equals the handle’s. A stale handle fails the lookup and never reaches a newer resource.
- The generation increments when a slot is freed. A slot whose generation would overflow is retired permanently.

**Bindless tables**

| Table | Holds | Indexed by |
| --- | --- | --- |
| Sampled images | Read-only textures | `Handle<Texture>.index` |
| Storage images | Read-write textures | A separate index, allocated on request |
| Samplers | Sampler states | `Handle<Sampler>.index` |
| Buffers | Not a table: buffers are reached by 64-bit device address | `Buffer::device_address()` |

Table sizes are set at startup from the device’s limits and a configured cap. Running out of slots is an allocation error, never undefined behaviour.

**Slot lifecycle**

1. **Free**: in the free list, generation *g*.
2. **Reserved**: taken by `create_*`; the descriptor is being written.
3. **Live**: the descriptor is written, and the handle is returned to the caller. A slot only becomes Live after its descriptor write, which avoids the class of bug where a slot is used before its descriptor exists.
4. **Retired at (timeline, value) pairs**: destroyed by the caller and recorded in the deletion queue with the highest assigned value of every timeline (see Deferred destruction). Its descriptor stays as it is, since in-flight frames may still use it.
5. **Free again**: once every recorded timeline has reached its value, the slot gets generation *g* + 1 and returns to the free list.

A slot’s descriptor is therefore written only while the slot is Reserved or, in debug mode, as it becomes Free. No valid submission can be using it at either time.

**Memory.** Vulkan memory is sub-allocated by Vulkan Memory Allocator inside `vk-shim`, so that allocator is trusted. Per-frame data lives in the upload ring, one region per frame in flight. Rattle code passes the shim a byte slice and an offset, and the shim copies it into mapped memory. This keeps raw pointers, which need handwritten proofs, out of the RHI. Transient memory aliasing is left to v1, when it can be added to the model first.

**Debug mode.**

- A slot is pointed at a magenta poison texture as it becomes Free, and never while it is Retired, when in-flight frames may still use it.
- Every free slot is poisoned from the start, and shaders compiled with `RHI_CHECKED` bring an index past the table back into it. So any index outside of the live slots shows as magenta.
- `Gpu::alive` lists the objects that were never destroyed, by the names that `Gpu::name` gave them. Rattle gives a function its caller’s line only in its Rust dialect, so there are no call sites.

## Backend extensibility

A backend implements one `Backend` trait. It is dispatched statically, so calls cost nothing extra at runtime. The engine is generic over the backend, and each Bazel target picks one, so `rhi` never depends on a backend. The code below is a sketch; exact Rattle syntax may differ.

```rust
// In the rhi crate
pub trait Backend {
    type Device: DeviceImpl;
    type CommandList: CommandListImpl;
    type Queue: QueueImpl;
    // ... one associated type per RHI object
}

// Main program of the game target
fn main() { engine::run::<rhi_vulkan::Vulkan>() }

// Main program of the test target
fn main() { engine::run::<rhi_null::Null>() }
```

**How each concept maps to Vulkan**

| RHI concept | Vulkan, through `vk-shim` |
| --- | --- |
| Bindless tables | Descriptor indexing, one set with update-after-bind and update-unused-while-pending |
| Buffer access | Buffer device address |
| `Barrier` | `vkCmdPipelineBarrier2` with image layout transitions |
| `Timeline` | Timeline semaphore |
| Push constants | `vkCmdPushConstants` |
| `begin_rendering` | Dynamic rendering |
| Indirect draws with count | `vkCmdDrawIndexedIndirectCount` |
| `set_index_buffer` | `vkCmdBindIndexBuffer` |
| `Surface` | `VkSurfaceKHR` and `VkSwapchainKHR` |
| Shaders | Slang, compiled to SPIR-V by `slang_shader`. The bindless tables are in `bindless.slang` |

**The C shim.** `vk-shim` exposes Vulkan as a short list of plain C functions, one per operation in the table. Rattle refuses a verdict for imports that use function pointers, so the shim follows these rules:

- Function loading, extension structs and validation callbacks stay inside the shim.
- Arguments are numbers, slices, and `repr(C)` structs of numbers. Vulkan objects are passed as 64-bit handles.
- The shim never calls back into Rattle. Validation messages go into a log that the RHI reads.
- The shim makes no decisions: it emits exactly the barriers and submissions it is given.
- Each function has a written contract, and every contract is reviewed, because Rattle does not check them.
- As axioms, the contracts say more than is true: that any handle, from any thread, is safe. Vulkan has undefined behaviour for a stale handle, a list that two threads share or invalid SPIR-V, and the shim can’t rule those out. So a verdict on a program with the Vulkan backend also trusts `rhi-vulkan` to call the shim as Vulkan’s valid usage rules ask. The proofs of `rhi`, the planner and the model don’t depend on any of this, as those crates import nothing.

**The null backend.** `rhi-null` implements the whole interface without a GPU. It records every command, barrier and submission as an abstract command stream in the formal model’s vocabulary. That stream feeds the executable model checker, so planner tests run without a GPU, including in CI.

### Keeping the interface portable

Vulkan is the only GPU backend. These rules keep Vulkan details inside `rhi-vulkan`, so that another backend could be added without redesigning the layers above it.

| Rule | Why it matters |
| --- | --- |
| `rhi`, the frame graph and the renderer never depend on `vk-shim` or `window-shim`, or name a Vulkan type. CI checks this | Vulkan details cannot leak upward |
| `rhi-null` implements the full `Backend` trait from M0 | The trait always has two implementations, so Vulkan assumptions show up early |
| Barriers name abstract `Access` values. Image layouts exist only in `rhi-vulkan` | Other APIs synchronize differently, and some have no layouts |
| Every pass declares its attachments with load and store operations | Some GPUs need this to render efficiently, and it is hard to add later |
| Optional features and limits come from `Capabilities`, never from the platform name | Backends can differ without special cases in the renderer |
| Each backend owns memory allocation, behind the common interface | Memory types and heaps differ by API |
| Shaders use one source language, and compiling them is a backend build step | Another backend can produce its own shader format |
| Losing and recreating the window surface is a normal, handled event | Window systems differ in when a surface goes away |
| Each backend shows that its barriers are at least as strong as the abstract ones (L1) | The planner proof B1 carries over to a new backend, which adds its own L1 |

`rhi-null` never drives a GPU, so portability stays unproven until a second GPU backend exists. Adding one may still change parts of `rhi`.

## Formal Vulkan sync model v0

The v0 model covers only the Vulkan the RHI emits: synchronization2 barriers, dynamic rendering, timeline semaphores and concurrent sharing. Within that subset it defines when two accesses to the same memory are safely ordered.

There are two models, and a proof between them.

- **`vulkan_model`** is written from the Vulkan specification, in Vulkan's own terms: its flags by their bit numbers, `vkCmdPipelineBarrier2` with all of its barriers, `vkQueueSubmit2`, `vkWaitSemaphores`, layouts and valid usage. Its comments quote the sentence that each rule is from. `lemmas/Examples.antt` proves that right uses are free of data races by it, and that common mistakes are not.
- **`rhi_model`** is what the planner reasons in and what the checker runs. It is simpler and somewhat stricter.
- **`guarantees`** proves that whatever is hazard-free by the second is free of data races by the first, once lowered. So nothing rests on `rhi_model` being right about Vulkan: a mistake in it that mattered would break that proof.

The rest of this section describes the rules that they share.

**In scope**

- Command streams on up to 3 queues (graphics, async compute, transfer).
- `vkCmdPipelineBarrier2` with buffer and image memory barriers, stage and access masks, and image layout transitions.
- Dynamic rendering: attachment load ops count as writes, or reads for `LOAD`; store ops count as writes.
- Timeline semaphore signals and waits on submissions, and host waits.
- Resources at whole-buffer, or image mip and layer range, granularity.
- Host access to mapped memory (uploads and readbacks).

**Out of scope, assumed absent**

- Subpasses and render pass objects, `VkEvent`, binary semaphores (except swapchain, treated as a trusted boundary), queue family ownership transfers, memory aliasing, sparse binding, and the shader memory model.

**Events.** Each command becomes one or more *access events*. An event *e* has a queue *q(e)*, a position in that queue’s submission order, a pipeline stage *s(e)*, an access kind *a(e)* (read or write), and a subresource set *res(e)*. A layout transition is an event that both reads and writes its subresources.

**Synchronization operations.** Barriers, and matched semaphore signals and waits, are *operations*. Each has a first scope and a second scope.

| Operation | First scope | Second scope |
| --- | --- | --- |
| Barrier | Earlier commands on its queue, at its source stages | Later commands on its queue, at its destination stages |
| Signal, matched by a wait for a value ≥ the signalled one | All earlier commands on the signalling queue | Later commands on the waiting queue, at the wait stages |
| Host wait for a timeline value | What the matching signal comes after | What the CPU does later |
| Submission | What the CPU did before it | All commands of the submission and later ones on its queue |

The barriers of one `vkCmdPipelineBarrier2` don't chain with each other, only with those of earlier and later calls. No wait of a queue has the host's stage, and no chain on a queue goes through it.

Operation *o* *chains* to a later operation *o′* if some stage of some queue, at a point between them, is in both *o*’s second scope and *o′*’s first scope. No event has to occur there: two back-to-back barriers chain if the first’s destination stages and the second’s source stages overlap.

**Dependencies.** The model derives two relations between events. Both are defined over a chain of operations o₁, …, oₙ with n ≥ 1, in which each chains to the next.

- **Execution dependency**, e₁ →exec e₂: there is a chain with e₁ in o₁’s first scope and e₂ in oₙ’s second scope. A barrier’s resource range doesn’t limit its execution dependency.
- **Memory dependency**, e₁ →mem e₂: there is such a chain, and in it an operation that makes e₁’s write *available*, and that operation or a later one that makes it *visible* to e₂. The chain has to start at the operation that makes the write available, since "the availability operation happens-before the visibility operation". It isn't enough that something else has flushed the write by then, such as a signal that nothing waited for.
  - A barrier makes the write available if e₁ is in its own first scope, its source access mask includes a(e₁), and its range covers the overlap of res(e₁) and res(e₂).
  - A barrier makes it visible if e₂ is in its own second scope, its destination access mask includes a(e₂), and its range covers that overlap.
  - A signal makes every write in its first scope available, and its wait makes all available writes visible to every access in its second scope.

**Layout transitions.** A barrier’s transition event happens after the barrier’s first scope and before its second. A write that the barrier makes available has a memory dependency to the transition, and an earlier read in its first scope has an execution dependency to it. The transition’s own write is available at once, and the same barrier, or a later one in a chain, makes it visible.

**The hazard-freedom condition.** Two events *conflict* if their subresources overlap and at least one writes. A command stream *S* is hazard-free when every conflicting pair is ordered, by a memory dependency after a write and an execution dependency after a read:

```latex
\mathrm{HF}(S) \iff \forall\, e_1 \neq e_2 \in S,\ \mathrm{conflict}(e_1, e_2):\quad \big(\mathrm{write}(e_1) \wedge e_1 \xrightarrow{\text{mem}} e_2\big) \,\vee\, \big(\mathrm{read}(e_1) \wedge e_1 \xrightarrow{\text{exec}} e_2\big) \,\vee\, (\text{the same with } e_1, e_2 \text{ swapped})
```

Two conflicting events on different queues with no dependency either way violate HF, because they are unordered.

**Layout condition.** Each image subresource has a current layout, changed only by transition events. Every access requires a specific layout (for example, sampled reads require `SHADER_READ_ONLY_OPTIMAL` or `GENERAL`). The stream is layout-correct when every access finds its required layout at its position in dependency order. A read after a transition from `UNDEFINED`, with no write in between, is flagged as reading undefined contents.

**Host condition.** The CPU may write or reuse memory last used by a submission with signal value *v* only after a host wait observes the timeline at or past *v*. To read what the GPU wrote, it also needs a barrier that shows the write to the host's stage, recorded before the signal that it waits for. `HostRead` gives that barrier.

**Across frames.** The model treats the frame stream as unbounded. A window of recent frames isn’t enough to check it: a texture written in frame 1 and first read in frame 100 still needs a memory dependency and the right layout, however few frames are in flight. So the checker and the planner carry a *resource state* from frame to frame. For each subresource it holds:

- the current layout, and whether the contents are defined;
- the last write, which of its accesses still need a flush, and the queues, stages and accesses that come after it and to which it is visible;
- the reads since that write, by queue and stage.

An older access needs no record, since any new one that conflicts with it is ordered through these. The state’s size is bounded by the number of live subresources, queues and stages, and not by the number of frames. Destroying a resource drops its state. Proofs use induction over frames, with the resource state as the invariant.

**Two forms of the model**

| Form | Purpose | Implementation |
| --- | --- | --- |
| Executable checker (`rhi-model`) | Checks every command stream from `rhi-null` in tests and CI | Rattle; checks each event against the resource state, following chains with vector clocks kept per queue and stage |
| Formal definition | The statement proofs are made against | AnTT, Rattle’s proof language; kept line-for-line in step with the checker |

**How the model is checked against reality.** It is tested, not proved, to match Vulkan.

1. **Against the spec:** `vulkan_model` quotes the Vulkan specification for its rules, and the published synchronization examples are test cases of the checker.
2. **Against Khronos validation:** recorded streams are replayed on real devices with synchronization validation enabled. The checker has to report every hazard that the layer does, including in deliberately broken streams. The reverse doesn’t hold: the layer can’t see what a shader reaches through a device address, so it misses hazards on bindless buffers that the checker finds. Each such difference is reviewed by hand. `differential` does this for random streams of copies, dispatches and draws. One difference in the other direction is known: a write may follow a read of a buffer by a barrier on *another* resource, since Vulkan limits only a barrier's memory dependency to its resource. The layer reports that write anyway. The test accepts such a report only if the checker makes it too once each resource is left with its own barriers. The planner never relies on it.
3. **Against hardware:** small concurrency test programs, each with a missing barrier, run on AMD, NVIDIA and Intel GPUs. Where hardware shows a bad outcome the model allows, the model is wrong. Hardware that tolerates a missing barrier proves nothing.

**What has run where.** `differential` does the second and the third on each device: it compares the checker with the layer, and if the checker accepts a stream, the GPU has to leave the contents that the copies give one after another.

| Device | Driver | Result for 2,000 streams, over all three queues |
| --- | --- | --- |
| NVIDIA RTX 5080 | Mesa's `dzn`, over Direct3D 12 | The checker misses nothing that the layer reports. All 930 streams that it accepts are right, and 15 that it refuses went wrong |
| AMD Radeon, integrated | The same | The same, but 1 that it refuses went wrong |
| CPU | Mesa's `llvmpipe` | The same for 300 streams, but a CPU driver reorders little |
| Intel | | Not run, for want of the hardware |

`dzn` isn't a conformant driver, and turns Vulkan's barriers into Direct3D's before the GPU's own driver sees them. So a run on each vendor's own Vulkan driver is still to do, with `bazel test //:vulkan_tests` on such a machine. That run is put off to M5. The streams copy by commands and by compute shaders. They don't draw, so races with attachments aren't looked for. On these devices the transfer queue is another name for the graphics queue.

**Trusted base.** The driver, the GPU, the driver’s shader compiler, `vk-shim` and the contracts assumed for it, Rattle itself (a research preview with known holes), and the claim that `vulkan_model` matches the Vulkan specification.

## Proof obligations

v0 has to prove the 9 properties in the first table, and does. Together they rule out stale handles, use-after-free on the GPU, missing or wrong barriers, and frame-overlap bugs for every command stream the planner can emit. Every obligation is also checked at runtime by `rhi-model` in CI, so a gap in a proof still shows up as a failing test.

**What it comes to.** `every_frame_is_sound` in `guarantees/lemmas/Theorems.antt` says this, of any number of frames:

> If Vulkan does what `vulkan_model` says, and each pass touches only what it declared or, on the graphics queue, reads in a shader what was settled, then for every buffer and every image subresource there is no data race, each access and layout transition finds the image in the right layout, and no barrier command has two barriers for it.

`every_run_is_timely` adds that timeline values only go up, and that every wait is for a value that was already submitted. The premises are what the contracts of `Planner`, `submissions` and the Vulkan backend's list and `submit` give. The assumptions below say what is outside.

**Required for v0**

| ID | Property | Component | How it’s established |
| --- | --- | --- | --- |
| H1 | A stale handle never resolves to a live resource: lookup succeeds only when the generations match | Slot tables | Proof on the slot table, plus an invariant that a slot’s generation only increases |
| H2 | A bindless slot is held by at most one Live resource at a time | Slot allocator | Proof over the free list and the lifecycle state machine |
| H3 | A slot becomes Live only after its descriptor write, the write is visible to every submission that can reference the handle, and the descriptor doesn’t change again until the slot is Free | Bindless tables | Proof over the lifecycle, plus the descriptor write modelled as a host write in the sync model |
| D1 | A slot or memory block is reused only after every timeline has passed the value recorded at destruction, which is at least that of any submission that may use it | Deletion queue | Proof over the deletion queue and the host condition |
| B1 | **Planner soundness:** for every valid frame graph, the emitted stream satisfies HF (the hazard-freedom condition) | Barrier planner | The central proof, against the formal model; induction over passes, then over frames, with the resource state as the invariant |
| B2 | **Layout correctness:** every image access finds its required layout, and no read sees undefined contents | Barrier planner | Proof against the model’s layout condition |
| F1 | The CPU writes a frame slot’s command pools and upload region only after the frame timeline reaches *F* − *N* | Frame scheduler | Proof against the host condition |
| F2 | Upload ring regions handed out in one frame never overlap regions still in use by in-flight frames | Upload ring | Proof on the ring allocator, with wraparound |
| Q1 | **Deadlock-freedom:** every timeline wait has a matching signal earlier in the cross-queue dependency order, and signalled values are strictly increasing | Submission planner | Proof that the queue dependency graph of each frame is acyclic, plus monotonic counters |

**Where the proofs are**

| ID | Statement |
| --- | --- |
| H1, H2, H3 | The contracts of `SlotTable` in `rhi/src/slots.rt`, and `rhi/proofs/Stale.antt`. `settle_described` in `rhi_framegraph/src/gpu.rt` requires the backend's evidence (`Described` in `rhi/src/evidence.rt`) that a slot's descriptor is written before its handle is out |
| D1 | `freed_only_when_passed` in `rhi/lemmas/Deleting.antt`, and `delete_after` and `Passed` in `rhi_framegraph/src/frames.rt` |
| B1, B2 | `never_a_hazard` and `always_accepted` in `rhi_framegraph/lemmas/Safety.antt`, for all that `specs/Lives.antt` says can happen to a part of a resource: any plans of any passes, the CPU's waits and the CPU's accesses. The planner's code meets `specs/Planning.antt` by its contract. `lemmas/Settled.antt` brings settled resources back to these |
| B1, B2 for what is recorded | `submitted_is_safe` in `rhi_framegraph/lemmas/Recording.antt`: lists that hold what the plan says, submitted as it says, are a stream that B1 and B2 are about. The contracts of `begin` and `submissions` give its premises, whoever records the groups. It asks `Performs` only of the caller's passes, since the uploads' copies are proved to do what they declare (`lemmas/Uploads.antt`). Each list was begun for its submission's queue. A pass's own commands can't add a barrier, since `PassList` has none |
| F1 | `reuse` in `rhi_framegraph/src/frames.rt` requires evidence that the frame's timelines have passed, which only the backend's `wait` and `reached` give (`Reached` in `rhi/src/evidence.rt`) |
| Submitting | `Takes` in `rhi_framegraph/specs/Recording.antt`, the contract of `Frames::submit`: the device took the plan's submissions, all of them, in order, with nothing between |
| Uploads come first | `uploads_lead` in `rhi_framegraph/lemmas/Leading.antt`: the first submission of a plan starts with all of the frame's uploads, and nothing else has any. `split` requires it |
| What a call asks for | `Does` in `rhi_vulkan/specs/Commands.antt`: a draw's ranges, a dispatch's group counts, the offsets and sizes of a copy, the pipeline, the index buffer and the scissor are recorded as the caller gave them. `PassList` and an upload's `record` have the same contracts |
| A slot's object is its own | `Table` in `rhi_vulkan/src/table.rt`: whatever threads put in or take out, `get` and `take` give only an object that was made for that slot. The lock's invariant says so. A surface texture's semaphores have its slot by an invariant of `Texture` |
| F2 | `rhi/specs/Ring.antt` |
| Q1 | `never_deadlocks` in `rhi_framegraph/lemmas/Timing.antt`, for all that `specs/Runs.antt` says can happen |
| L1, L2 | `rhi_vulkan/lemmas/Lowering.antt` |
| All of B1, B2, Q1, L1 and L2, about Vulkan itself | `guarantees/lemmas/Theorems.antt`. `Lives` and `Runs` in `specs/Lives.antt` say what can happen, and `specs/Frames.antt` what Vulkan does with a submission. That no read sees undefined contents is still B2's, as Vulkan allows such a read |
| L1, L2 for what Vulkan is told | `Adds` in `rhi_vulkan/specs/Commands.antt`, which every method of the Vulkan list is proved to meet: a barrier is one `vkCmdPipelineBarrier2` with the lowered masks, the layouts and the subresources of exactly the barriers that were asked for, a copy is one copy between the right slots, and nothing else records either. `Tells` in `specs/Submission.antt` says the same of the lists, waits and signals of a `vkQueueSubmit2` |

**What they assume or leave out**

- A pass touches what it says it does or may read as settled, and writes once what it says it writes (`Performs` in `specs/Streams.antt`, and `CallersKeep` in `guarantees/specs/Frames.antt`). Nothing can check that of a bindless shader but validation. All draws to an attachment count as one write, since Vulkan orders those itself. The descriptors and attachments that a pass uses are taken to name the layout of the declared use.
- The binary semaphores and the presentation of a window are outside `vulkan_model`, and so is anything that would share or free memory in use. A texture of a window starts as new when it is acquired.
- That a queue supports the stages it is given, and a stage the accesses, is tested under validation and not proved.
- Proofs see the Vulkan commands only in a ghost record that `rhi_vulkan/src/commands.rt` keeps beside its calls of the shim. That each of its functions makes the call that it records, and that `vk_shim.c` passes it on to Vulkan, is read and tested, not proved.
- Each Vulkan object is given its slot, and an image its aspect, in the few places of `rhi_vulkan/src` where Vulkan gives the handle. That those places name the right slot is read, as no contract sees which handle Vulkan makes.
- What starts and ends rendering, with its attachments, and what sets the viewport or the push constants is recorded only as no barrier and no copy, as `CommandList`'s contracts say no more of it. `Does` is a contract of each call by itself. The theorems about whole frames are still about what is touched, and not about what is drawn or copied.
- That a backend passes on what it notes in the `SubmissionLog` is trusted. The Vulkan backend's `submit` notes the submission and then makes one call of the shim, with what `Tells` is about.
- `submit` panics if a group is missing or is of another frame.
- Evidence is as good as the backend that gives it. The Vulkan backend makes `Reached` and `Described` only in `rhi_vulkan/src/reports.rt`, each beside the call of the shim that it is about, and that file is trusted with the shim. Any code can call the constructors, so that only backends do is read. Evidence doesn't name its device, and a frame loop has only one.
- The timelines and slots of a whole frame loop are threads' shared state, whose invariants are those of the types behind the locks.

**Required before the Vulkan backend ships**

| ID | Property | Component | How it’s established |
| --- | --- | --- | --- |
| L1 | **Lowering soundness:** the backend’s lowering of an abstract `Barrier` gives at least the stage, access and layout guarantees of the abstract barrier | `rhi-vulkan` | Proof per mapping-table entry |
| L2 | Each abstract `Access` maps to a Vulkan layout that permits that access | `rhi-vulkan` | Exhaustive check over the `Access` enum, at compile time |

**Valuable, deferred to v1**

| ID | Property | Component | How it’s established |
| --- | --- | --- | --- |
| P1 | **Pass culling:** a culled pass has no output any remaining pass or the swapchain reads | Frame graph | Proof over the graph’s reachability |
| P2 | **No redundant barriers:** every emitted barrier is needed by some conflicting pair | Barrier planner | Proof of minimality; affects performance, not correctness |
| P3 | **Determinism:** the same frame graph always produces the same command stream | Planner | Proof, or testing by hashing streams; enables caching and replay |
| A1 | **Aliasing safety:** resources sharing memory never have overlapping lifetimes in dependency order | Transient allocator | Proof, once aliasing is added to the model |

**Enforced by Rattle’s type system, no proof needed**

- A `CommandList` or `CommandPool` is used by one thread at a time (`&mut self`, `Send` without `Sync`).
- A `Handle<Texture>` cannot be passed where a `Handle<Buffer>` is expected.
- No backend-specific type leaks into `rhi`: the crate does not depend on `vk-shim`.

## Roadmap and open questions

Build the model and the null backend before any GPU code, so every later milestone is checked from its first commit.

**Milestones, in order**

1. **M0, the foundation:** the `rhi` crate’s types and traits, `rhi-null`, and the executable checker `rhi-model`, with the spec’s synchronization examples as tests. M0 also has to show that Rattle gives a verdict for a small program that calls a C shim. If it does not, the plan changes before more is built.
2. **M1, Vulkan on Linux:** device creation and the hardware-floor check, bindless tables, a window surface, one graphics queue, and a GPU-driven sample scene using indirect draws.
3. **M2, the frame graph and barrier planner:** planner output checked by `rhi-model` in CI, plus differential testing against Khronos synchronization validation on real GPUs. For v0, runs over Direct3D 12 are enough.
4. **M3, async:** async-compute and transfer queues, timeline semaphores, streaming uploads with `UploadTicket`, async pipeline compilation, and pipeline precaching at load time.
5. **M4, proofs:** proofs for the v0 obligations H1 to Q1, plus L1 and L2. This completes v0.
6. **M5, native drivers:** `//:vulkan_tests` on NVIDIA's, AMD's and Intel's own Vulkan drivers. This isn't part of v0.

**v1 priorities**

- **Transient memory aliasing.** Add aliasing to the model, prove A1, then enable it in the planner.
- **Split barriers.** Start a transition right after the last use and finish it just before the next, so other work overlaps the wait. On Vulkan this needs `VkEvent`, so events join the model first and B1 is re-proved.
- **No redundant barriers (P2).** Treat this as a v1 requirement. Until it is proved, `rhi-model` reports redundant barriers in CI.

**Open questions**

- [ ] **Rattle maintenance:** Rattle is unmaintained and accepts no contributions. The pin is commit `3237c14`. Do we keep a fork for compiler fixes?
- [ ] **Kernel version:** Rattle’s model assumes Linux 6.18 behavior and an x86-64-v3 processor. Which distributions and SteamOS versions match closely enough to support?
- [ ] **Frames in flight:** 2 has lower latency, 3 has fewer stalls on slow frames. `Frames::new` takes either. Measure on a GPU.
- [x] **Shader language:** Slang, compiled to SPIR-V by a build step.
- [x] **Windowing library:** GLFW, for X11. Wayland desktops run it through XWayland, and `rhi_vulkan` takes a Wayland surface from another library.
- [ ] **Queue sharing:** when do exclusive sharing and ownership transfers pay off enough to add to the model?
- [ ] **Prototype first?** Build the M1 sample on wgpu, to settle the renderer’s needs before the custom RHI exists?
- [ ] **Work graphs:** what should the `Capabilities` flag promise, given that support differs by API and vendor? v0 only reserves the flag.

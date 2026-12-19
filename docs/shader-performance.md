# PC shader performance changes

This change is based on `804d73a757cb2342f4f10bc567cce0eade4836e3`.
It preserves shader quality settings, material baking, terrain attributes and draw order.
It does not establish an FPS improvement on a particular GPU or shader pack.

## Changes

- Consecutive terrain command buffers can reuse the raster state when all of its
  inputs match. The key includes viewport/scissor, depth/stencil, blending,
  culling, polygon offset, colour masks, shader program, render target and shadow
  mode. State invalidation forces the next draw to apply it again. Per-chunk
  transforms, vertex and quad data, uploads, shader uniforms and framebuffer
  preparation still run. This reduces redundant state calls; it is not a
  multi-draw or shared-buffer arena implementation.
- The material baker retains a small contiguous cache and adds indexed lookup for
  larger caches. Keys compare each field explicitly, including float bits;
  texture versions still cause the existing material texture to be rebaked.
  Expiry, failed bakes and compaction keep the index consistent. The existing
  512-entry trim threshold remains a soft threshold, not a hard memory limit.
- Center-depth readback uses three pixel buffers and fences. A zero-timeout poll
  maps only completed transfers, retains the last valid depth while busy and
  skips new samples if all slots are occupied. Resize, pack reload and unload
  release pending resources. This removes unconditional mapping of an unfinished
  transfer; it does not guarantee that every graphics-driver operation is free
  of stalls. Sync objects are part of the existing OpenGL 3.3 requirement.
- Shader conditional preprocessing joins backslash-newline continuations before
  evaluation, including CRLF. Emitted source retains physical line positions,
  include markers and multi-line definitions. This is a compatibility fix,
  separate from the performance changes.

## Repeatable checks

With Python 3 and a C++17 GCC/Clang-compatible compiler:

```sh
python3 tools/tests/run_shader_tests.py
```

The tests run the real preprocessor, real baker with GL doubles, real readback
queue with GL doubles, and the renderer's extracted raster-state code against a
state recorder. They check behavior rather than game FPS. Set `CXX` to choose the
compiler. The compiler commands use GCC/Clang flags, not MSVC's `cl` syntax.

The optional Linux smoke test uses a real surfaceless EGL/OpenGL context:

```sh
python3 tools/tests/run_shader_tests.py --egl
```

It checks completed depth values, buffer reuse and release with work pending.
It can use a software Mesa renderer; success does not represent hardware game
performance or prove visual compatibility with a complete shader pack.

## Game validation before release

Compare the original build and this patch with identical GPU/driver, window
resolution, world, camera, view distance, texture pack and shader pack version and
profile. Keep render scale, shadow resolution/distance, VSync and frame limit the
same. Warm up chunk uploads and shader compilation before recording frame times.

Check shaders off and on, opaque terrain, transparent water/glass, shadows,
entities with layered/tinted materials, normal-mapped blocks, rain and the hand.
Exercise resizing, pack switching, leaving/reentering a world and split-screen
fallback. Record median and p95 frame time, and CPU/GPU time if available.

Further terrain batching requires shared vertex storage and correct per-chunk
transforms. It should be implemented and measured separately. Keep the current
normal/tangent/mid-UV data until an equivalent precomputed representation has
been validated; replacing it with approximate attributes can change pack output.

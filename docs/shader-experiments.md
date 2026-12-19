# Experimental shader changes and GPU profiler

This tree is the "second pass" patch set plus the items below. Everything is switchable at run time
with environment variables, so one build can be A/B tested.

## Profiler: `LCE_SHADER_PROFILE=1`

Measures GPU time (GL timer queries, read a few frames late so nothing stalls) and CPU time for each
stage of a shader-pack frame and logs the average every 120 frames to `latest.log`:

    [ShaderProfile] avg over 120 frames (ms): TOTAL gpu 14.20 cpu 6.10 | setup gpu 0.05 cpu 0.20 | opaque gpu 4.10 cpu 3.00 | shadow gpu 3.60 cpu 2.10 | ...

Stages: `setup` (clears, setup/begin passes), `opaque` (main terrain/entities), `shadow` (shadow map,
including its translucent layers), `shadow-mips+opaque`, `prepare+depthcopy+deferred`, `translucent`,
`hand`, `composite+final` (all composite passes, final pass, FXAA). Names that occur twice in a frame
are summed. Large `gpu` with small `cpu` = GPU bound; the reverse = CPU / driver bound.

## Experiments: `LCE_SHADER_EXP`

Unset or `all` enables everything; `none` gives the baseline behaviour; or list names, e.g.
`LCE_SHADER_EXP=depthskip,shadowblit`.

- `depthskip`: depthtex1 / depthtex2 are full-resolution depth+stencil blits. They are skipped when no
  linked program samples them. Programs that link later update the mask, so a late discovery can leave
  one frame of stale data.
- `shadowblit`: the opaque-only copy of the shadow map (shadowtex1) is skipped when no program samples it.
- `terrainbind`: drops two `glBindSampler` calls per chunk draw (sampler objects are ignored for buffer
  textures).

At load the log line `experiments: ...` shows what is active and which textures the pack samples.

## Not implemented

- Shared chunk buffer arenas / multi-draw (#5). Each chunk owns its own GL buffers, VAO and vertex
  texture; merging them changes the game-side chunk buffer allocator and cannot be validated without a GPU.
- Hoisting derived matrices out of the vertex shader (#6). They are expanded only for legacy
  `gl_ModelViewProjectionMatrix` / `gl_NormalMatrix` use, the per-vertex cost is small, and some GPUs
  already hoist uniform-only math. Use the profiler numbers to decide whether it is worth doing.

## Windows (cmd / PowerShell)

    set LCE_SHADER_PROFILE=1&& set LCE_SHADER_EXP=none&& start "" game.exe
    $env:LCE_SHADER_PROFILE="1"; $env:LCE_SHADER_EXP="all"; .\game.exe

Tests: `tools/tests/shader_experiments_test.cpp` (GCC/Clang, same setup as the pipeline cache test).

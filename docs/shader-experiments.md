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
`LCE_SHADER_EXP=depthskip,shadowblit` (names: depthskip, shadowblit, terrainbind, dsabind, fbobind).

- `depthskip`: depthtex1 / depthtex2 are full-resolution depth+stencil blits. They are skipped when no
  linked program samples them. Programs that link later update the mask, so a late discovery can leave
  one frame of stale data.
- `shadowblit`: the opaque-only copy of the shadow map (shadowtex1) is skipped when no program samples it.
- `terrainbind`: drops two `glBindSampler` calls per chunk draw (sampler objects are ignored for buffer
  textures).

- `dsabind`: binds the two terrain-data textures with `glBindTextureUnit` (GL 4.5), 2 GL calls per chunk
  or entity draw instead of 5. Falls back to the old path if the driver lacks it.
- `fbobind`: skips `glBindFramebuffer` in `PrepareTargets` when the renderer's own cache says that
  framebuffer is already bound (the cache is reset whenever targets are created or stages change).

At load the log line `experiments: ...` shows what is active and which textures the pack samples.

- `uniformcache`: frame uniforms (`glUniform*`) are only re-sent when their value changed since the last
  upload to that program. Before, every uniform of every program was re-sent every frame.
- `bindcache`: texture/sampler binds on the pack units (10 and up) are skipped when the same texture and
  sampler are already bound there. Units below 10 are shared with the renderer's cache and always bound.
- `compositecache`: composite passes skip `glFramebufferTexture2D` for attachments that already hold the
  right texture and skip an identical `glDrawBuffers`.

`compositecache` also changes how a batch of composite passes (`RunPasses`) runs: the composite framebuffer is
bound once per batch instead of twice per pass, the fixed raster state (6x `glDisable`, colour/depth mask) is
set once per batch, the 8 framebuffer attachments are no longer detached after every pass (every pass re-sets
all 8 slots before drawing, and the cache tracks the real attachments exactly), and the `blend.*` properties
of each pass are parsed once. Pack texture units that were never bound in a frame are not unbound at the end
of the frame.

All three caches are cleared at the start and end of every frame and whenever targets, shadow targets or
custom images are destroyed or recreated, because GL may reuse deleted texture names. The log line
`experiments (cpu caches): ...` shows which are on.

## Profiler levels

`LCE_SHADER_PROFILE=1` logs the stages below. `LCE_SHADER_PROFILE=2` additionally times every shader pass
separately (`pass composite`, `pass composite1`, ... `pass final`), so the log shows which pass costs the
most CPU or GPU. Level 2 writes much longer lines.

## Reading the profiler stage names

The segments are timed between marks, so the names describe where a mark sits: `shadow` is the shadow-map
pass; `shadow-mips` the shadow mipmap generation; `shadowcomp+prepare` the pack's shadowcomp and prepare
passes; `main-opaque` the main opaque pass (terrain, entities) up to the translucent stage;
`composite+final` every composite pass and the final pass; `endworld-tail` the cleanup after the last pass.
`opaque` is normally ~0.

## Chunk arenas (on by default; `LCE_CHUNK_ARENA=0` turns them off)

Sodium-style first stage. Instead of one GL buffer, one vertex array and two buffer textures per chunk,
terrain chunk meshes are packed into a few shared 32 MiB arenas (`RangeAllocator`, 64-byte aligned so
`gl_VertexID >> 2` quad indexing is unchanged). Every chunk in an arena then shares the same VAO and the
same terrain-data textures, so per chunk the renderer skips `glBindVertexArray` and the two texture binds.
Draws still use `glDrawElementsBaseVertex` with the chunk's offset inside the arena as base vertex.
Shaders, vertex format and uniforms are unchanged. Arenas are created on demand; emptied arenas are
kept as spares (up to 2) and only destroyed beyond that, because re-creating a 32 MiB buffer caused hitches, and chunks larger than half an arena keep their own buffer. If
`GL_MAX_TEXTURE_BUFFER_SIZE` is too small the feature turns itself off. The log shows
`chunk arenas enabled` and `chunk arena N created`.

Not yet done (stage 2): one `glMultiDrawElementsBaseVertex`/indirect call per arena. That needs the
per-chunk offset to come from `gl_DrawID` instead of the per-chunk constants upload, i.e. shader changes.

## Not implemented

- Multi-draw across chunks (stage 2 of #5, see above).
- Hoisting derived matrices out of the vertex shader (#6). They are expanded only for legacy
  `gl_ModelViewProjectionMatrix` / `gl_NormalMatrix` use, the per-vertex cost is small, and some GPUs
  already hoist uniform-only math. Use the profiler numbers to decide whether it is worth doing.

## Windows (cmd / PowerShell)

    set LCE_SHADER_PROFILE=1&& set LCE_SHADER_EXP=none&& start "" game.exe
    $env:LCE_SHADER_PROFILE="1"; $env:LCE_SHADER_EXP="all"; .\game.exe

Tests: `tools/tests/shader_experiments_test.cpp` (GCC/Clang, same setup as the pipeline cache test).

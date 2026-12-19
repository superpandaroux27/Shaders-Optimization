// Behavioural test for the ShaderPipeline caches (blend properties, draw buffers, memory barriers).
// Built against the real ShaderPipeline.cpp with a recording GL double; no GPU needed.
// Compile with -fno-access-control (GCC/Clang) so the test can poke private pipeline state.
// The output-equivalence checks also build against the original (uncached) pipeline when compiled
// without -DLCE_EXPECT_CACHES, which is how the patch was compared with the baseline.
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "platform/pc/Log.hpp"
#include "platform/pc/PcPaths.hpp"
#include "game/core/XLanguage.hpp"
#include "platform/pc/shaderpack/ShaderPackManager.hpp"
#include "platform/pc/shaderpack/ShaderPipeline.hpp"

namespace Gl
{
#define DEFINE_GL(returnType, name, parameters) name##Function name = nullptr;
LCE_GL_FUNCTIONS(DEFINE_GL)
LCE_GL_OPTIONAL_FUNCTIONS(DEFINE_GL)
#undef DEFINE_GL
}

void Logger::Write(LogLevel, const char*, ...) const {}
const std::string& PcSaveRoot()
{
    static const std::string root = ".";
    return root;
}
unsigned int XGetLanguage() { return 0; }

namespace
{
int drawBufferCalls = 0;
int bindFramebufferCalls = 0;
int memoryBarrierCalls = 0;
std::vector<GLenum> lastDrawBuffers;

void LCE_GL_APIENTRY FakeBindFramebuffer(GLenum, GLuint) { ++bindFramebufferCalls; }
void LCE_GL_APIENTRY FakeFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint) {}
void LCE_GL_APIENTRY FakeDrawBuffers(GLsizei count, const GLenum* buffers)
{
    ++drawBufferCalls;
    lastDrawBuffers.assign(buffers, buffers + count);
}
void LCE_GL_APIENTRY FakeMemoryBarrier(GLbitfield) { ++memoryBarrierCalls; }

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                                                   \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

void SetProperties(const std::string& text)
{
    ShaderMacros none;
    ShaderPackOptions options;
    ShaderPackManager::Get().mProperties = ShaderPackProperties();
    ShaderPackManager::Get().mProperties.Parse(text, none, none, options);
}
}

int main()
{
    Gl::BindFramebuffer = FakeBindFramebuffer;
    Gl::FramebufferTexture2D = FakeFramebufferTexture2D;
    Gl::DrawBuffers = FakeDrawBuffers;
    Gl::MemoryBarrier = FakeMemoryBarrier;

    SetProperties("blend.gbuffers_water=SRC_ALPHA ONE_MINUS_SRC_ALPHA ONE ZERO\n"
                  "blend.gbuffers_water.colortex1=off\n"
                  "blend.gbuffers_terrain=off\n"
                  "blend.gbuffers_bad=SRC_ALPHA NOPE ONE ZERO\n"
                  "blend.shadow=off\n"
                  "blend.world-1/gbuffers_water=ONE ONE ONE ONE\n");

    ShaderPipeline& pipeline = ShaderPipeline::Get();
    pipeline.mWidth = pipeline.mHeight = 64;
    pipeline.mShadowResolution = 128;
    pipeline.mGbufferFramebuffer = 7;
    pipeline.mShadowFramebuffer = 9;
    for (int buffer = 0; buffer < 4; ++buffer)
    {
        pipeline.mColor[buffer].textures[0] = 100 + buffer;
        pipeline.mColor[buffer].width = pipeline.mColor[buffer].height = 64;
    }
    pipeline.mShadowColor[0] = 200;

    ShaderLinkedProgram linked;
    linked.name = 1;

    // ---- gbuffers_water: explicit blend + per-buffer off
    ShaderProgramSource water;
    water.name = "gbuffers_water";
    water.drawBuffers = {0, 1};
    pipeline.mCurrentSource = &water;
    ShaderDrawTarget target;
    const int draws = 50;
    for (int i = 0; i < draws; ++i)
    {
        target = ShaderDrawTarget();
        CHECK(pipeline.PrepareTargets(&linked, target));
        CHECK(target.blendOverride && target.blendEnable);
        CHECK(target.blend[0] == Gl::SRC_ALPHA && target.blend[1] == Gl::ONE_MINUS_SRC_ALPHA);
        CHECK(target.blend[2] == Gl::ONE && target.blend[3] == Gl::ZERO);
        CHECK(target.bufferBlendOff == 2u);
        CHECK(target.framebuffer == 7 && target.width == 64);
    }
    CHECK(lastDrawBuffers.size() == 2 && lastDrawBuffers[0] == Gl::COLOR_ATTACHMENT0
          && lastDrawBuffers[1] == Gl::COLOR_ATTACHMENT0 + 1);
#ifdef LCE_EXPECT_CACHES
    CHECK(drawBufferCalls == 1);  // baseline: one glDrawBuffers per draw
#else
    CHECK(drawBufferCalls == draws);
#endif

    // ---- gbuffers_terrain: blend off
    ShaderProgramSource terrain;
    terrain.name = "gbuffers_terrain";
    terrain.drawBuffers = {0, 1, 2};
    pipeline.mCurrentSource = &terrain;
    target = ShaderDrawTarget();
    CHECK(pipeline.PrepareTargets(&linked, target));
    CHECK(target.blendOverride && !target.blendEnable && target.bufferBlendOff == 0u);
    CHECK(lastDrawBuffers.size() == 3);  // different list -> must be re-issued

    // ---- invalid blend factors and a program without any blend property
    ShaderProgramSource bad;
    bad.name = "gbuffers_bad";
    bad.drawBuffers = {0};
    pipeline.mCurrentSource = &bad;
    target = ShaderDrawTarget();
    CHECK(pipeline.PrepareTargets(&linked, target));
    CHECK(!target.blendOverride);
    ShaderProgramSource plain;
    plain.name = "gbuffers_basic";
    plain.drawBuffers = {0};
    pipeline.mCurrentSource = &plain;
    target = ShaderDrawTarget();
    CHECK(pipeline.PrepareTargets(&linked, target));
    CHECK(!target.blendOverride && target.bufferBlendOff == 0u);

    // ---- world-prefixed override wins when mWorld is set (cache is per loaded pack/world)
    pipeline.mWorld = "world-1";
    ShaderProgramSource nether;
    nether.name = "gbuffers_water";
    nether.drawBuffers = {0};
    pipeline.mCurrentSource = &nether;
    target = ShaderDrawTarget();
    CHECK(pipeline.PrepareTargets(&linked, target));
    CHECK(target.blendOverride && target.blendEnable && target.blend[0] == Gl::ONE && target.blend[3] == Gl::ONE);
    pipeline.mWorld.clear();

    // ---- shadow pass uses its own framebuffer, cache slot and shadowcolor names
    SetProperties("blend.shadow=off\nblend.shadow.shadowcolor0=off\n");
    ShaderProgramSource shadow;
    shadow.name = "shadow";
    shadow.drawBuffers = {0};
    pipeline.mCurrentSource = &shadow;
    pipeline.mInShadow = true;
    int before = drawBufferCalls;
    for (int i = 0; i < 10; ++i)
    {
        target = ShaderDrawTarget();
        CHECK(pipeline.PrepareTargets(&linked, target));
        CHECK(target.framebuffer == 9 && target.width == 128);
        CHECK(target.blendOverride && !target.blendEnable && target.bufferBlendOff == 1u);
    }
#ifdef LCE_EXPECT_CACHES
    CHECK(drawBufferCalls - before == 1);
#else
    CHECK(drawBufferCalls - before == 10);
#endif
    pipeline.mInShadow = false;

#ifdef LCE_EXPECT_CACHES
    // ---- cache invalidation re-issues glDrawBuffers (BeginShadow / resize / reload paths)
    pipeline.mCurrentSource = &water;
    target = ShaderDrawTarget();
    pipeline.PrepareTargets(&linked, target);
    before = drawBufferCalls;
    pipeline.PrepareTargets(&linked, target);
    CHECK(drawBufferCalls == before);
    pipeline.InvalidateDrawBufferCache();
    pipeline.PrepareTargets(&linked, target);
    CHECK(drawBufferCalls == before + 1);
    // a different framebuffer name (e.g. recreated FBO) is never skipped
    pipeline.mGbufferFramebuffer = 8;
    pipeline.PrepareTargets(&linked, target);
    CHECK(drawBufferCalls == before + 2);
    pipeline.mGbufferFramebuffer = 7;

    // ---- memory barriers only when the pack really uses compute / images / SSBOs
    CHECK(!pipeline.DetectMemoryOps());
    pipeline.mComputeSupported = pipeline.mImagesSupported = pipeline.mBuffersSupported = true;
    pipeline.mUsesMemoryOps = false;
    memoryBarrierCalls = 0;
    pipeline.Barrier();
    CHECK(memoryBarrierCalls == 0);
    pipeline.mImages.emplace_back();
    CHECK(pipeline.DetectMemoryOps());
    pipeline.mImages.clear();
    pipeline.mBufferObjects[2].bytes = 16;
    CHECK(pipeline.DetectMemoryOps());
    pipeline.mBufferObjects[2].bytes = 0;
    CHECK(!pipeline.DetectMemoryOps());
    pipeline.mUsesMemoryOps = true;
    pipeline.Barrier();
    CHECK(memoryBarrierCalls == 1);
    pipeline.mComputeSupported = pipeline.mImagesSupported = pipeline.mBuffersSupported = false;
    pipeline.Barrier();
    CHECK(memoryBarrierCalls == 1);
#endif

    std::printf("Shader pipeline cache tests passed (%s)\n",
#ifdef LCE_EXPECT_CACHES
                "patched"
#else
                "baseline equivalence"
#endif
    );
    return 0;
}

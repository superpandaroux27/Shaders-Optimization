// Tests for the experimental shader optimisations (blit skipping, terrain bind) and the GPU profiler.
// Build with -fno-access-control; uses a recording GL double, no GPU required.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "platform/pc/Log.hpp"
#include "platform/pc/PcPaths.hpp"
#include "game/core/XLanguage.hpp"
#include "platform/pc/shaderpack/ShaderPackManager.hpp"
#include "platform/pc/shaderpack/ShaderPipeline.hpp"
#include "platform/pc/shaderpack/ShaderProfiler.hpp"

namespace Gl
{
#define DEFINE_GL(returnType, name, parameters) name##Function name = nullptr;
LCE_GL_FUNCTIONS(DEFINE_GL)
LCE_GL_OPTIONAL_FUNCTIONS(DEFINE_GL)
#undef DEFINE_GL
}

static int sLogCalls = 0;
void Logger::Write(LogLevel, const char*, ...) const { ++sLogCalls; }
const std::string& PcSaveRoot()
{
    static const std::string root = ".";
    return root;
}
unsigned int XGetLanguage() { return 0; }

namespace
{
int blits = 0, bindSamplers = 0;
GLuint nextQuery = 1;
std::set<GLuint> liveQueries;
GLuint activeQuery = 0;
int framesSubmitted = 0, queriesGenerated = 0;
std::map<GLuint, int> queryFrame;

void LCE_GL_APIENTRY FakeBlit(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) { ++blits; }
void LCE_GL_APIENTRY FakeBindSampler(GLuint, GLuint) { ++bindSamplers; }
void LCE_GL_APIENTRY Noop1(GLenum) {}
void LCE_GL_APIENTRY FakeBindFb(GLenum, GLuint) {}
void LCE_GL_APIENTRY FakeFbTex(GLenum, GLenum, GLenum, GLuint, GLint) {}
void LCE_GL_APIENTRY FakeActiveTexture(GLenum) {}
void LCE_GL_APIENTRY FakeBindTexture(GLenum, GLuint) {}
void LCE_GL_APIENTRY FakeMemBarrier(GLbitfield) {}

void LCE_GL_APIENTRY FakeGenQueries(GLsizei n, GLuint* ids)
{
    for (int i = 0; i < n; ++i)
    {
        ids[i] = nextQuery++;
        liveQueries.insert(ids[i]);
        ++queriesGenerated;
    }
}
void LCE_GL_APIENTRY FakeDeleteQueries(GLsizei n, const GLuint* ids)
{
    for (int i = 0; i < n; ++i)
        liveQueries.erase(ids[i]);
}
void LCE_GL_APIENTRY FakeBeginQuery(GLenum target, GLuint id)
{
    if (target != Gl::TIME_ELAPSED || activeQuery != 0 || !liveQueries.count(id))
        std::abort();  // nested / invalid timer query
    activeQuery = id;
    queryFrame[id] = framesSubmitted;
}
void LCE_GL_APIENTRY FakeEndQuery(GLenum)
{
    if (activeQuery == 0)
        std::abort();
    activeQuery = 0;
}
void LCE_GL_APIENTRY FakeQueryuiv(GLuint id, GLenum, GLuint* out)
{
    *out = (framesSubmitted - queryFrame[id] >= 2) ? 1 : 0;  // GPU finishes a frame late
}
void LCE_GL_APIENTRY FakeQueryui64(GLuint id, GLenum, GLuint64* out)
{
    (void)id;
    *out = 2000000;  // 2 ms
}

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                                                   \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
}

int main()
{
    setenv("LCE_SHADER_PROFILE", "1", 1);  // read once, when the profiler singleton is first created
    Gl::BlitFramebuffer = FakeBlit;
    Gl::BindSampler = FakeBindSampler;
    Gl::BindFramebuffer = FakeBindFb;
    Gl::FramebufferTexture2D = FakeFbTex;
    Gl::ActiveTexture = FakeActiveTexture;
    Gl::BindTexture = FakeBindTexture;
    Gl::Disable = Noop1;
    Gl::MemoryBarrier = FakeMemBarrier;

    ShaderPipeline& pipeline = ShaderPipeline::Get();
    pipeline.mWidth = pipeline.mHeight = 32;
    pipeline.mShadowResolution = 64;

    // ---- sampled texture scan
    ShaderLinkedProgram program;
    CHECK(ShaderPipeline::SampledBits(program) == 0);
    program.samplers.push_back({ShaderSource_DepthTex0, -1, 0, false, false});
    CHECK(ShaderPipeline::SampledBits(program) == 0);  // depthtex0 is the live depth, never blitted
    program.samplers.push_back({ShaderSource_DepthTex1, -1, 1, false, false});
    program.samplers.push_back({ShaderSource_ShadowTex1, -1, 2, true, false});
    CHECK(ShaderPipeline::SampledBits(program) == (ShaderPipeline::Sampled_Depth1 | ShaderPipeline::Sampled_ShadowTex1));
    pipeline.mSampledMask = 0;
    pipeline.NoteLinked(program);
    CHECK(pipeline.mSampledMask == (ShaderPipeline::Sampled_Depth1 | ShaderPipeline::Sampled_ShadowTex1));
    CHECK(program.usageScanned);
    program.samplers.push_back({ShaderSource_DepthTex2, -1, 3, false, false});
    pipeline.NoteLinked(program);  // already scanned: must not re-scan
    CHECK((pipeline.mSampledMask & ShaderPipeline::Sampled_Depth2) == 0);

    // ---- shadowtex1 blit
    pipeline.mInShadow = true;
    pipeline.mExpShadowBlitSkip = true;
    pipeline.mSampledMask = 0;
    blits = 0;
    pipeline.mShadowOpaqueCopied = false;
    pipeline.EndShadowOpaque();
    CHECK(blits == 0 && pipeline.mShadowOpaqueCopied);
    pipeline.mSampledMask = ShaderPipeline::Sampled_ShadowTex1;
    pipeline.EndShadowOpaque();
    CHECK(blits == 1);
    pipeline.mExpShadowBlitSkip = false;
    pipeline.mSampledMask = 0;
    pipeline.EndShadowOpaque();
    CHECK(blits == 2);  // experiment off = baseline behaviour
    pipeline.mInShadow = false;

    // ---- depth copies at the translucent boundary
    pipeline.mInWorld = true;
    pipeline.mPrepareDone = true;
    auto translucentBlits = [&](bool skip, unsigned mask) {
        pipeline.mTranslucent = false;
        pipeline.mDepth2Copied = false;
        pipeline.mExpDepthSkip = skip;
        pipeline.mSampledMask = mask;
        blits = 0;
        pipeline.BeginTranslucent();
        return blits;
    };
    CHECK(translucentBlits(true, 0) == 0);
    CHECK(translucentBlits(true, ShaderPipeline::Sampled_Depth1) == 1);
    CHECK(translucentBlits(true, ShaderPipeline::Sampled_Depth2) == 1);
    CHECK(translucentBlits(true, ShaderPipeline::Sampled_Depth1 | ShaderPipeline::Sampled_Depth2) == 2);
    CHECK(translucentBlits(false, 0) == 2);  // baseline copies both
    // hand: depthtex2 only when sampled and not already copied
    pipeline.mDepth2Copied = false;
    pipeline.mExpDepthSkip = true;
    pipeline.mSampledMask = 0;
    blits = 0;
    pipeline.BeginHand();
    CHECK(blits == 0);
    pipeline.mDepth2Copied = false;
    pipeline.mSampledMask = ShaderPipeline::Sampled_Depth2;
    pipeline.BeginHand();
    CHECK(blits == 1);
    pipeline.mInWorld = false;

    // ---- terrain data binds
    pipeline.mExpTerrainBind = true;
    bindSamplers = 0;
    pipeline.BindTerrainData(5, 6);
    CHECK(bindSamplers == 0);
    pipeline.mExpTerrainBind = false;
    pipeline.BindTerrainData(5, 6);
    CHECK(bindSamplers == 2);

    // ---- profiler: ring of timer queries
    Gl::GenQueries = FakeGenQueries;
    Gl::DeleteQueries = FakeDeleteQueries;
    Gl::BeginQuery = FakeBeginQuery;
    Gl::EndQuery = FakeEndQuery;
    Gl::GetQueryObjectuiv = FakeQueryuiv;
    Gl::GetQueryObjectui64v = FakeQueryui64;
    ShaderProfiler& profiler = ShaderProfiler::Get();
    CHECK(profiler.Enabled());
    sLogCalls = 0;
    const int frames = 250;
    for (int frame = 0; frame < frames; ++frame)
    {
        profiler.BeginFrame();
        profiler.Mark("setup");
        profiler.Mark("shadow");
        profiler.Mark("opaque");
        profiler.Mark("shadow");  // repeated names are summed
        profiler.Mark("composite");
        profiler.EndFrame();
        ++framesSubmitted;
    }
    CHECK(activeQuery == 0);
    CHECK(queriesGenerated <= 4 * 5 + 5);   // queries are recycled, not leaked
    CHECK(sLogCalls >= 1 && sLogCalls <= 3);  // ~one report per 120 frames
    profiler.Release();
    CHECK(liveQueries.empty());

    std::printf("Shader experiment + profiler tests passed (%d queries generated, %d reports)\n", queriesGenerated,
                sLogCalls);
    return 0;
}

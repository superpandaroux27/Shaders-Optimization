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
std::vector<std::string> glLog;
GLuint fboModel[8] = {};
int stateCalls = 0;
int uniformCalls = 0, fbTextureCalls = 0, drawBufferCalls = 0, blits = 0, bindSamplers = 0, activeTextures = 0, bindTextures = 0, bindTextureUnits = 0, bindFramebuffers = 0;
GLuint nextQuery = 1;
std::set<GLuint> liveQueries;
GLuint activeQuery = 0;
int framesSubmitted = 0, queriesGenerated = 0;
std::map<GLuint, int> queryFrame;

void LCE_GL_APIENTRY FakeBlit(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) { ++blits; }
void LCE_GL_APIENTRY FakeBindSampler(GLuint, GLuint) { ++bindSamplers; }
void LCE_GL_APIENTRY Noop1(GLenum) {}
void LCE_GL_APIENTRY FakeBindFb(GLenum, GLuint) { ++bindFramebuffers; }
void LCE_GL_APIENTRY FakeBindTextureUnit(GLuint, GLuint) { ++bindTextureUnits; }
void LCE_GL_APIENTRY FakeDrawBuffers(GLsizei, const GLenum*) { ++drawBufferCalls; }
void LCE_GL_APIENTRY FakeUniform1i(GLint, GLint) { ++uniformCalls; }
void LCE_GL_APIENTRY FakeUniform1f(GLint, GLfloat) { ++uniformCalls; }
void LCE_GL_APIENTRY FakeUniform3f(GLint, GLfloat, GLfloat, GLfloat) { ++uniformCalls; }
void LCE_GL_APIENTRY FakeUniformMat4(GLint, GLsizei, GLboolean, const GLfloat*) { ++uniformCalls; }
void LCE_GL_APIENTRY FakeFbTex(GLenum, GLenum attachment, GLenum, GLuint texture, GLint)
{
    ++fbTextureCalls;
    if (attachment >= Gl::COLOR_ATTACHMENT0 && attachment < Gl::COLOR_ATTACHMENT0 + 8)
        fboModel[attachment - Gl::COLOR_ATTACHMENT0] = texture;  // what the real framebuffer would now hold
}
void LCE_GL_APIENTRY FakeDisable(GLenum cap) { ++stateCalls; glLog.push_back("Disable " + std::to_string(cap)); }
void LCE_GL_APIENTRY FakeEnable(GLenum cap) { glLog.push_back("Enable " + std::to_string(cap)); }
void LCE_GL_APIENTRY FakeColorMask(GLboolean, GLboolean, GLboolean, GLboolean) { ++stateCalls; }
void LCE_GL_APIENTRY FakeDepthMask(GLboolean) { ++stateCalls; }
void LCE_GL_APIENTRY FakeBlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d)
{
    glLog.push_back("BlendFuncSeparate " + std::to_string(a) + " " + std::to_string(b) + " " + std::to_string(c) + " " + std::to_string(d));
}
void LCE_GL_APIENTRY FakeDisablei(GLenum, GLuint index) { glLog.push_back("Disablei " + std::to_string(index)); }
void LCE_GL_APIENTRY FakeBlendFuncSeparatei(GLuint index, GLenum a, GLenum b, GLenum c, GLenum d)
{
    glLog.push_back("BlendFuncSeparatei " + std::to_string(index) + " " + std::to_string(a) + " " + std::to_string(b) + " " + std::to_string(c) + " " + std::to_string(d));
}
void LCE_GL_APIENTRY FakeActiveTexture(GLenum) { ++activeTextures; }
void LCE_GL_APIENTRY FakeBindTexture(GLenum, GLuint) { ++bindTextures; }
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
    Gl::Disable = FakeDisable;
    Gl::Enable = FakeEnable;
    Gl::ColorMask = FakeColorMask;
    Gl::DepthMask = FakeDepthMask;
    Gl::BlendFuncSeparate = FakeBlendFuncSeparate;
    Gl::Disablei = FakeDisablei;
    Gl::BlendFuncSeparatei = FakeBlendFuncSeparatei;
    Gl::FramebufferTexture2D = FakeFbTex;
    Gl::MemoryBarrier = FakeMemBarrier;
    Gl::DrawBuffers = FakeDrawBuffers;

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

    // ---- DSA bind: 2 calls, no active-texture traffic; falls back when the entry point is missing
    pipeline.mExpDsaBind = true;
    Gl::BindTextureUnit = FakeBindTextureUnit;
    activeTextures = bindTextures = bindTextureUnits = bindSamplers = 0;
    pipeline.BindTerrainData(5, 6);
    CHECK(bindTextureUnits == 2 && activeTextures == 0 && bindTextures == 0 && bindSamplers == 0);
    Gl::BindTextureUnit = nullptr;
    activeTextures = bindTextures = bindTextureUnits = bindSamplers = 0;
    pipeline.BindTerrainData(5, 6);
    CHECK(bindTextureUnits == 0 && bindTextures == 2 && activeTextures == 3 && bindSamplers == 2);
    pipeline.mExpDsaBind = false;
    Gl::BindTextureUnit = FakeBindTextureUnit;
    activeTextures = bindTextures = bindTextureUnits = 0;
    pipeline.BindTerrainData(5, 6);
    CHECK(bindTextureUnits == 0 && bindTextures == 2);  // experiment off = original path
    Gl::BindTextureUnit = nullptr;

    // ---- persistent (arena) terrain textures: identical pairs are skipped, per-chunk ones never are
    pipeline.mExpDsaBind = true;
    Gl::BindTextureUnit = FakeBindTextureUnit;
    pipeline.ForgetTerrainBindings();
    bindTextureUnits = 0;
    pipeline.BindTerrainData(21, 22, true);
    CHECK(bindTextureUnits == 2);
    pipeline.BindTerrainData(21, 22, true);
    CHECK(bindTextureUnits == 2);                 // same arena pair: skipped
    pipeline.BindTerrainData(21, 0, true);
    CHECK(bindTextureUnits == 4);                 // chunk without quad data: pair changed
    pipeline.BindTerrainData(21, 22, true);
    CHECK(bindTextureUnits == 6);
    pipeline.BindTerrainData(30, 31, false);      // per-chunk textures: always bound, memo dropped
    CHECK(bindTextureUnits == 8);
    pipeline.BindTerrainData(30, 31, false);
    CHECK(bindTextureUnits == 10);
    pipeline.BindTerrainData(21, 22, true);       // units now hold chunk textures: must rebind
    CHECK(bindTextureUnits == 12);
    pipeline.ForgetTerrainBindings();             // arena created/destroyed, stage change, ...
    pipeline.BindTerrainData(21, 22, true);
    CHECK(bindTextureUnits == 14);
    pipeline.BindTerrainData(40, 41, true);       // second arena
    CHECK(bindTextureUnits == 16);
    pipeline.mExpDsaBind = false;
    Gl::BindTextureUnit = nullptr;

    // ---- framebuffer bind skipped only when the caller says it is already bound
    pipeline.mGbufferFramebuffer = 7;
    pipeline.mShadowFramebuffer = 9;
    for (int buffer = 0; buffer < 2; ++buffer)
    {
        pipeline.mColor[buffer].textures[0] = 100 + buffer;
        pipeline.mColor[buffer].width = pipeline.mColor[buffer].height = 32;
    }
    ShaderProgramSource source;
    source.name = "gbuffers_terrain";
    source.drawBuffers = {0, 1};
    pipeline.mCurrentSource = &source;
    ShaderLinkedProgram linked;
    linked.name = 1;
    ShaderDrawTarget target;
    pipeline.mExpFboBind = true;
    bindFramebuffers = 0;
    CHECK(pipeline.PrepareTargets(&linked, target, 7));
    CHECK(bindFramebuffers == 0 && target.framebuffer == 7);  // already bound
    CHECK(pipeline.PrepareTargets(&linked, target, 3));
    CHECK(bindFramebuffers == 1 && target.framebuffer == 7);  // other framebuffer bound
    CHECK(pipeline.PrepareTargets(&linked, target));
    CHECK(bindFramebuffers == 2);                              // unknown binding
    pipeline.mInShadow = true;
    CHECK(pipeline.PrepareTargets(&linked, target, 9));
    CHECK(bindFramebuffers == 2 && target.framebuffer == 9);
    CHECK(pipeline.PrepareTargets(&linked, target, 7));
    CHECK(bindFramebuffers == 3);                              // gbuffer is bound, shadow wanted
    pipeline.mInShadow = false;
    pipeline.mExpFboBind = false;
    CHECK(pipeline.PrepareTargets(&linked, target, 7));
    CHECK(bindFramebuffers == 4);                              // experiment off = always bind

    // ---- frame uniform value cache
    Gl::Uniform1i = FakeUniform1i;
    Gl::Uniform1f = FakeUniform1f;
    Gl::Uniform3f = FakeUniform3f;
    Gl::UniformMatrix4fv = FakeUniformMat4;
    {
        ShaderLinkedProgram uniforms;
        uniforms.frameUniforms.push_back({ShaderUniform_ViewWidth, 1});
        uniforms.frameUniforms.push_back({ShaderUniform_CameraPosition, 2});
        uniforms.frameUniforms.push_back({ShaderUniform_GbufferModelView, 3});
        ShaderLinkedProgram other = uniforms;  // a second program has its own cache
        pipeline.mFrameValues[ShaderUniform_ViewWidth][0] = 1920.0f;
        pipeline.mFrameValues[ShaderUniform_CameraPosition][0] = 1.0f;
        pipeline.mFrameValues[ShaderUniform_GbufferModelView][5] = 2.0f;

        pipeline.mExpUniformCache = true;
        uniformCalls = 0;
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 3);                       // first upload sends everything
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 3);                       // nothing changed: nothing sent
        pipeline.mFrameValues[ShaderUniform_CameraPosition][1] = 64.0f;
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 4);                       // only the vec3 that changed
        pipeline.mFrameValues[ShaderUniform_GbufferModelView][15] = 1.0f;
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 5);                       // last matrix element counts
        pipeline.mFrameValues[ShaderUniform_CameraPosition][3] = 9.0f;  // component beyond a vec3: ignored
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 5);
        pipeline.UploadFrameUniforms(other);
        CHECK(uniformCalls == 8);                       // independent per-program cache
        pipeline.mExpUniformCache = false;
        pipeline.UploadFrameUniforms(uniforms);
        CHECK(uniformCalls == 11);                      // experiment off = original behaviour
    }

    // ---- pack sampler binding cache (units >= FirstPack only)
    {
        pipeline.mColor[0].textures[0] = 100;
        pipeline.mColor[0].textures[1] = 101;
        pipeline.mColor[1].textures[0] = 110;
        pipeline.mColor[1].textures[1] = 111;
        pipeline.mColor[0].current = pipeline.mColor[1].current = 0;
        ShaderLinkedProgram samplers;
        samplers.samplers.push_back({ShaderSource_ColorTex0, -1, ShaderTextureUnit_FirstPack, false, false});
        samplers.samplers.push_back({ShaderSource_ColorTex0 + 1, -1, ShaderTextureUnit_FirstPack + 1, false, false});
        samplers.samplers.push_back({ShaderSource_ColorTex0, -1, 5, false, false});  // renderer-shared unit

        pipeline.mExpBindCache = true;
        pipeline.InvalidateBindCaches();
        activeTextures = bindTextures = bindSamplers = 0;
        pipeline.BindSamplers(samplers, false);
        CHECK(bindTextures == 3 && bindSamplers == 3 && activeTextures == 4);
        activeTextures = bindTextures = bindSamplers = 0;
        pipeline.BindSamplers(samplers, false);
        CHECK(bindTextures == 1 && bindSamplers == 1);   // only the low unit is re-bound
        pipeline.mColor[0].current = 1;                  // ping-pong flip changes the texture on two units
        activeTextures = bindTextures = bindSamplers = 0;
        pipeline.BindSamplers(samplers, false);
        CHECK(bindTextures == 2);
        pipeline.InvalidateBindCaches();                  // targets recreated / frame boundary
        activeTextures = bindTextures = bindSamplers = 0;
        pipeline.BindSamplers(samplers, false);
        CHECK(bindTextures == 3);
        pipeline.mExpBindCache = false;
        activeTextures = bindTextures = bindSamplers = 0;
        pipeline.BindSamplers(samplers, false);
        CHECK(bindTextures == 3 && activeTextures == 4);  // experiment off = original behaviour
        pipeline.mColor[0].current = 0;
    }

    // ---- composite attachments and draw buffers
    {
        pipeline.mExpCompositeCache = true;
        pipeline.InvalidateBindCaches();
        fbTextureCalls = 0;
        pipeline.AttachCompositeTexture(0, 100);
        CHECK(fbTextureCalls == 1);
        pipeline.mCompositeAttachedValid = true;         // RunPass sets this after the attach loop
        pipeline.AttachCompositeTexture(0, 100);
        CHECK(fbTextureCalls == 1);                      // same texture on the same slot
        pipeline.AttachCompositeTexture(0, 101);
        CHECK(fbTextureCalls == 2);                      // ping-pong flip
        pipeline.AttachCompositeTexture(1, 7);
        CHECK(fbTextureCalls == 3);                      // a slot with a new texture
        pipeline.InvalidateBindCaches();
        pipeline.AttachCompositeTexture(0, 101);
        CHECK(fbTextureCalls == 4);                      // after recreate: never trusted
        GLenum buffers[2] = {Gl::COLOR_ATTACHMENT0, Gl::COLOR_ATTACHMENT0 + 1};
        drawBufferCalls = 0;
        pipeline.SetDrawBuffers(2, 55, 2, buffers);
        pipeline.SetDrawBuffers(2, 55, 2, buffers);
        CHECK(drawBufferCalls == 1);
        pipeline.InvalidateBindCaches();
        pipeline.SetDrawBuffers(2, 55, 2, buffers);
        CHECK(drawBufferCalls == 2);
        pipeline.mExpCompositeCache = false;
        pipeline.mCompositeAttachedValid = true;
        fbTextureCalls = 0;
        pipeline.AttachCompositeTexture(0, 101);
        pipeline.AttachCompositeTexture(0, 101);
        CHECK(fbTextureCalls == 2);                      // experiment off = always attach
    }

    // ---- composite attachment cache vs the real framebuffer (randomised model test)
    {
        Gl::FramebufferTexture2D = FakeFbTex;
        unsigned int seed = 99;
        auto next = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        for (int mode = 0; mode < 2; ++mode)
        {
            pipeline.mExpCompositeCache = mode == 0;
            pipeline.InvalidateBindCaches();
            for (GLuint& slot : fboModel)
                slot = 0;
            for (int step = 0; step < 20000; ++step)
            {
                if (next() % 50 == 0)
                {
                    // targets destroyed: GL detaches deleted textures by itself, then the pipeline invalidates
                    for (GLuint& slot : fboModel)
                        slot = 0;
                    pipeline.InvalidateBindCaches();
                }
                // one composite pass: random outputs, texture names from a tiny pool so repeats are common
                int count = 1 + static_cast<int>(next() % 8);
                GLuint wanted[8] = {};
                for (int slot = 0; slot < count; ++slot)
                    wanted[slot] = 1 + next() % 3;
                for (int slot = 0; slot < count; ++slot)
                    pipeline.AttachCompositeTexture(slot, wanted[slot]);
                for (int slot = count; slot < 8; ++slot)
                    pipeline.AttachCompositeTexture(slot, 0);
                pipeline.mCompositeAttachedValid = true;
                for (int slot = 0; slot < 8; ++slot)
                    CHECK(fboModel[slot] == wanted[slot]);  // the pass would render into the right textures
                pipeline.EndCompositePass();
            }
        }
        pipeline.mExpCompositeCache = true;
    }

    // ---- composite batch: raster state, framebuffer binding
    {
        pipeline.mExpCompositeCache = true;
        pipeline.InvalidateBindCaches();
        pipeline.mInPassBatch = true;
        stateCalls = 0;
        pipeline.SetPassRasterState();
        CHECK(stateCalls == 8);
        pipeline.SetPassRasterState();
        pipeline.SetPassRasterState();
        CHECK(stateCalls == 8);                         // same batch: set once
        bindFramebuffers = 0;
        pipeline.BindCompositeFramebuffer();
        pipeline.BindCompositeFramebuffer();
        CHECK(bindFramebuffers == 1);
        pipeline.ReleasePassFramebuffer(false);
        CHECK(bindFramebuffers == 1);                   // stays bound between passes of a batch
        pipeline.ReleasePassFramebuffer(true);
        CHECK(bindFramebuffers == 2 && !pipeline.mPassFboBound);  // the final pass always unbinds
        pipeline.mInPassBatch = false;
        stateCalls = 0;
        pipeline.SetPassRasterState();
        pipeline.SetPassRasterState();
        CHECK(stateCalls == 16);                        // outside a batch (final pass): never skipped
        bindFramebuffers = 0;
        pipeline.BindCompositeFramebuffer();
        pipeline.BindCompositeFramebuffer();
        pipeline.ReleasePassFramebuffer(false);
        CHECK(bindFramebuffers == 3);

        // RunPasses() on a family with no passes must leave no batch state behind
        pipeline.mPassFboBound = true;
        bindFramebuffers = 0;
        pipeline.RunPasses(ShaderPass_Composite);
        CHECK(!pipeline.mInPassBatch && !pipeline.mPassStateSet && !pipeline.mPassFboBound);
        CHECK(bindFramebuffers == 1);                   // unbinds once at the end of the batch
        pipeline.mExpCompositeCache = false;
        pipeline.mInPassBatch = true;
        stateCalls = 0;
        pipeline.SetPassRasterState();
        pipeline.SetPassRasterState();
        CHECK(stateCalls == 16);                        // experiment off = original behaviour
        pipeline.mInPassBatch = false;
        pipeline.mExpCompositeCache = true;
    }

    // ---- cached pass blend produces exactly the same GL calls as the original code
    {
        Gl::Disable = FakeDisable;
        Gl::Enable = FakeEnable;
        Gl::ColorMask = FakeColorMask;
        Gl::DepthMask = FakeDepthMask;
        Gl::BlendFuncSeparate = FakeBlendFuncSeparate;
        Gl::Disablei = FakeDisablei;
        Gl::BlendFuncSeparatei = FakeBlendFuncSeparatei;
        ShaderMacros none;
        ShaderPackOptions options;
        ShaderPackManager::Get().mProperties = ShaderPackProperties();
        ShaderPackManager::Get().mProperties.Parse(
            "blend.compositeA=SRC_ALPHA ONE_MINUS_SRC_ALPHA ONE ZERO\n"
            "blend.compositeA.colortex1=off\n"
            "blend.compositeA.colortex2=ONE ONE ONE ONE\n"
            "blend.compositeB=SRC_ALPHA BOGUS ONE ZERO\n"
            "blend.compositeC=off\n",
            none, none, options);
        const std::vector<int> written = {0, 1, 2};
        const char* names[] = {"compositeA", "compositeB", "compositeC", "compositeD"};
        for (const char* name : names)
        {
            std::vector<std::string> logs[2];
            for (int mode = 0; mode < 2; ++mode)
            {
                pipeline.mExpCompositeCache = mode == 1;
                ShaderProgramSource pass;
                pass.name = name;
                for (int repeat = 0; repeat < 3; ++repeat)  // repeats exercise the cached path
                {
                    glLog.clear();
                    pipeline.ApplyPassBlend(pass, written);
                    logs[mode] = glLog;
                }
            }
            CHECK(logs[0] == logs[1]);
        }
        pipeline.mExpCompositeCache = true;
    }

    // ---- profiler level parsing
    CHECK(ShaderProfiler::ParseLevel(nullptr) == 0);
    CHECK(ShaderProfiler::ParseLevel("") == 0);
    CHECK(ShaderProfiler::ParseLevel("0") == 0);
    CHECK(ShaderProfiler::ParseLevel("1") == 1);
    CHECK(ShaderProfiler::ParseLevel("yes") == 1);
    CHECK(ShaderProfiler::ParseLevel("2") == 2);
    CHECK(ShaderProfiler::ParseLevel("3") == 2);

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

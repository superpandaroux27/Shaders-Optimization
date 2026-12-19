#include "platform/pc/shaderpack/ShaderProfiler.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform/pc/Log.hpp"

static const Logger sLog("ShaderProfile");

namespace
{
double NowMs()
{
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}
const int kReportFrames = 120;
}

ShaderProfiler& ShaderProfiler::Get()
{
    static ShaderProfiler profiler;
    return profiler;
}

ShaderProfiler::ShaderProfiler()
{
    const char* value = std::getenv("LCE_SHADER_PROFILE");
    mEnabled = value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

GLuint ShaderProfiler::AcquireQuery()
{
    if (!mFreeQueries.empty())
    {
        GLuint query = mFreeQueries.back();
        mFreeQueries.pop_back();
        return query;
    }
    GLuint query = 0;
    Gl::GenQueries(1, &query);
    return query;
}

void ShaderProfiler::BeginFrame()
{
    if (!mEnabled)
        return;
    mSupported = Gl::GenQueries != nullptr && Gl::DeleteQueries != nullptr && Gl::BeginQuery != nullptr
                 && Gl::EndQuery != nullptr && Gl::GetQueryObjectuiv != nullptr && Gl::GetQueryObjectui64v != nullptr;
    if (!mSupported)
    {
        LOG_WARN(sLog, "GL timer queries are not available; profiling disabled");
        mEnabled = false;
        return;
    }
    if (mInFrame)
        EndFrame();  // a previous frame never closed; keep the ring consistent
    mCurrent = (mCurrent + 1) % 4;
    Frame& frame = mFrames[mCurrent];
    if (frame.pending)
        Retire(frame, false);  // the GPU is more than 3 frames behind: drop that sample
    frame.segments.clear();
    mInFrame = true;
    mSegmentOpen = false;
}

void ShaderProfiler::CloseSegment()
{
    if (!mSegmentOpen)
        return;
    Segment& segment = mFrames[mCurrent].segments.back();
    segment.cpuMs = NowMs() - segment.cpuStart;
    Gl::EndQuery(Gl::TIME_ELAPSED);
    mSegmentOpen = false;
}

void ShaderProfiler::Mark(const char* stage)
{
    if (!mEnabled || !mInFrame)
        return;
    CloseSegment();
    Segment segment;
    segment.name = stage;
    segment.query = AcquireQuery();
    segment.cpuStart = NowMs();
    Gl::BeginQuery(Gl::TIME_ELAPSED, segment.query);
    mFrames[mCurrent].segments.push_back(segment);
    mSegmentOpen = true;
}

void ShaderProfiler::EndFrame()
{
    if (!mEnabled || !mInFrame)
        return;
    CloseSegment();
    mInFrame = false;
    mFrames[mCurrent].pending = true;
    Collect();
}

void ShaderProfiler::Accumulate(const std::string& name, double gpuMs, double cpuMs)
{
    for (Total& total : mTotals)
    {
        if (total.name == name)
        {
            total.gpuMs += gpuMs;
            total.cpuMs += cpuMs;
            return;
        }
    }
    Total total;
    total.name = name;
    total.gpuMs = gpuMs;
    total.cpuMs = cpuMs;
    mTotals.push_back(total);
}

void ShaderProfiler::Retire(Frame& frame, bool read)
{
    for (Segment& segment : frame.segments)
    {
        if (read)
        {
            GLuint64 nanoseconds = 0;
            Gl::GetQueryObjectui64v(segment.query, Gl::QUERY_RESULT, &nanoseconds);
            Accumulate(segment.name, static_cast<double>(nanoseconds) * 1.0e-6, segment.cpuMs);
        }
        if (segment.query != 0)
            mFreeQueries.push_back(segment.query);
    }
    frame.segments.clear();
    frame.pending = false;
    if (read)
        ++mFramesAccumulated;
}

void ShaderProfiler::Collect()
{
    // Oldest first, so frames are reported in order; stop at the first one the GPU has not finished.
    for (int age = 3; age >= 1; --age)
    {
        Frame& frame = mFrames[(mCurrent + 4 - age) % 4];
        if (!frame.pending)
            continue;
        GLuint available = 0;
        if (!frame.segments.empty())
            Gl::GetQueryObjectuiv(frame.segments.back().query, Gl::QUERY_RESULT_AVAILABLE, &available);
        else
            available = 1;
        if (!available)
            break;
        Retire(frame, true);
    }
    if (mFramesAccumulated >= kReportFrames)
        Report();
}

void ShaderProfiler::Report()
{
    double gpuTotal = 0.0;
    double cpuTotal = 0.0;
    std::string line;
    const double frames = static_cast<double>(mFramesAccumulated);
    for (const Total& total : mTotals)
    {
        gpuTotal += total.gpuMs;
        cpuTotal += total.cpuMs;
        char part[160];
        std::snprintf(part, sizeof(part), " | %s gpu %.2f cpu %.2f", total.name.c_str(), total.gpuMs / frames,
                      total.cpuMs / frames);
        line += part;
    }
    LOG_INFO(sLog, "avg over %d frames (ms): TOTAL gpu %.2f cpu %.2f%s", mFramesAccumulated, gpuTotal / frames,
             cpuTotal / frames, line.c_str());
    mTotals.clear();
    mFramesAccumulated = 0;
}

void ShaderProfiler::Release()
{
    if (!mEnabled || !mSupported)
        return;
    if (mSegmentOpen)
        CloseSegment();
    for (Frame& frame : mFrames)
    {
        for (Segment& segment : frame.segments)
        {
            if (segment.query != 0)
                Gl::DeleteQueries(1, &segment.query);
        }
        frame = Frame();
    }
    for (GLuint query : mFreeQueries)
        Gl::DeleteQueries(1, &query);
    mFreeQueries.clear();
    mInFrame = false;
}

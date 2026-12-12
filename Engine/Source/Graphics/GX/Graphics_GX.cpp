#if API_GX

#include "Graphics/Graphics.h"
#include "EngineFeatures.h"
#include "Graphics/GraphicsTypes.h"
#include "Graphics/GX/GxTypes.h"
#include "Graphics/GX/GxUtils.h"

#include "System/System.h"

#include "Engine.h"
#include "Renderer.h"
#include "Log.h"
#include "Maths.h"
#include "Assets/Material.h"
#include "Assets/SkeletalMesh.h"
#include "Assets/StaticMesh.h"
#include "Assets/Material.h"
#include "Assets/Texture.h"
#include "Nodes/Widgets/Quad.h"
#include "Nodes/Widgets/Text.h"
#include "Assets/Font.h"
#include "Profiler.h"

#include "Nodes/3D/StaticMesh3d.h"
#include "Nodes/3D/SkeletalMesh3d.h"
#include "Nodes/3D/Particle3d.h"
#include "Nodes/3D/ShadowMesh3d.h"
#include "Nodes/3D/LightVolume3d.h"
#include "Nodes/3D/TextMesh3d.h"

#include "Assertion.h"
#include <stdlib.h>
#include <stdio.h>
#include <stddef.h>
#include <malloc.h>
#include <math.h>
#include <vector>
#include <unordered_map>
#include <algorithm>

#include <gccore.h>
#include <ogc/machine/processor.h>      // _CPU_ISR_Disable / Restore
// The GP FIFO. 256 KB froze a real GameCube (not Dolphin) once a frame sent more than it took:
// CPU-skinned meshes go through it a vertex at a time (GX_Position1x16 and the rest: 24 bytes a
// triangle), and a full character (seven meshes, ~9,600 triangles, ~230 KB) hung the GPU
// as it came into view, every time; 6,900 triangles never did. 1 MB holds that with room over.
#define DEFAULT_FIFO_SIZE    (1024*1024)

GxContext gGxContext;

#if PROFILING_ENABLED
// ---- GPU performance counters ---------------------------------------------------------------
// The GP counts one "perf0" metric at a time, so each frame measures one and they take turns.
// Every few seconds the per-frame average of each goes to the SD diagnostic log as a GPU line:
// what the GPU is busy with, which the CPU stats cannot tell. Clock counts are shown in ms of GP
// time; the rest in thousands a frame.
//   xfrm      the transform unit busy        xfWaitOut  transform stalled on setup/raster/pixels
//   xfWaitIn  transform starved of vertices  clip       clipping      gpClocks  the whole frame
//   tris / culled   triangles set up / back-face culled       quads  2x2 pixel quads drawn (fill)
// (libogc's GX_ReadGPMetric never writes its second output, so the "perf1" metrics -- texels,
// cache misses -- cannot be read through it; and PERF0_VERTICES reads 0 on hardware. What the
// display lists send is counted on the CPU instead: GxCountDraw, the dl... figures.)
void OctLog(const char* format, ...);

namespace
{
    struct GpMetric
    {
        uint32_t mPerf0;
        const char* mName;
        bool mClocks;       // a count of GP clocks (shown in ms)
    };

    const GpMetric kGpMetrics[] =
    {
        { GX_PERF0_XF_XFRM_CLKS,     "xfrm",      true  },
        { GX_PERF0_XF_WAIT_OUT,      "xfWaitOut", true  },
        { GX_PERF0_XF_WAIT_IN,       "xfWaitIn",  true  },
        { GX_PERF0_CLIP_CLKS,        "clip",      true  },
        { GX_PERF0_CLOCKS,           "gpClocks",  true  },
        { GX_PERF0_TRIANGLES,        "tris",      false },
        { GX_PERF0_TRIANGLES_CULLED, "culled",    false },
        { GX_PERF0_QUAD_NON0CVG,     "quads",     false },
    };
    const uint32_t kNumGpMetrics = sizeof(kGpMetrics) / sizeof(kGpMetrics[0]);

    // What the display lists sent, this log period.
    uint64_t sDlVerts = 0, sDlTris = 0;
    uint32_t sDlBatches = 0, sDlFrames = 0;
    // How often the GP FIFO was over its high watermark as a display list went in (fifoHi, % of them): there libogc
    // holds the CPU till the GPU has caught up -- the frame waiting on the GPU, not the CPU's own work.
    uint32_t sFifoChecks = 0, sFifoHi = 0;

    // GP clocks per millisecond: 162 MHz on the GameCube, 243 MHz on the Wii.
#if PLATFORM_GAMECUBE
    const double kGpClocksPerMs = 162000.0;
#else
    const double kGpClocksPerMs = 243000.0;
#endif

    double sGpSum[kNumGpMetrics] = {};
    uint32_t sGpFrames[kNumGpMetrics] = {};
    uint32_t sGpMetric = 0;
    bool sGpArmed = false;          // a counter chosen and cleared for the frame being drawn
    uint64_t sGpPeriodStartUs = 0;

    // At the start of a frame, with the GPU idle: choose this frame's counter and clear it. The
    // choice goes through the FIFO and the clear straight to the register, but with the GPU idle
    // nothing is counted between them either way.
    void GpMetricsArm()
    {
        if (sGpPeriodStartUs == 0)
        {
            sGpPeriodStartUs = SYS_GetTimeMicroseconds();
        }
        GX_SetGPMetric(kGpMetrics[sGpMetric].mPerf0, GX_PERF1_NONE);
        GX_Flush();
        GX_ClearGPMetric();
        sGpArmed = true;
    }

    // Once the GPU has finished a frame: its count is complete.
    void GpMetricsFrameDone()
    {
        if (!sGpArmed)
        {
            return;
        }
        sGpArmed = false;

        static uint32_t sEpoch = 0;
        if (sEpoch != OctPerfEpoch())           // (a new window asked for: start the sums over)
        {
            sEpoch = OctPerfEpoch();
            for (uint32_t m = 0; m < kNumGpMetrics; ++m)
            {
                sGpSum[m] = 0.0;
                sGpFrames[m] = 0;
            }
            sDlVerts = sDlTris = 0;
            sDlBatches = sDlFrames = 0;
            sFifoChecks = sFifoHi = 0;
            sGpMetric = (sGpMetric + 1) % kNumGpMetrics;
            sGpPeriodStartUs = SYS_GetTimeMicroseconds();
            return;
        }

        u32 c0 = 0, c1 = 0;
        GX_ReadGPMetric(&c0, &c1);
        sGpSum[sGpMetric] += c0;
        sGpFrames[sGpMetric]++;
        sGpMetric = (sGpMetric + 1) % kNumGpMetrics;
        sDlFrames++;

        const uint64_t nowUs = SYS_GetTimeMicroseconds();
        if (nowUs - sGpPeriodStartUs < 5000000)
        {
            return;
        }
        sGpPeriodStartUs = nowUs;

        char line[500];
        int at = snprintf(line, sizeof(line), "GPU");
        for (uint32_t m = 0; m < kNumGpMetrics; ++m)
        {
            const double avg = sGpFrames[m] ? sGpSum[m] / sGpFrames[m] : 0.0;
            if (at < int(sizeof(line)) - 32)
            {
                at += kGpMetrics[m].mClocks ? snprintf(line + at, sizeof(line) - at, " %s=%.1fms", kGpMetrics[m].mName, avg / kGpClocksPerMs)
                                            : snprintf(line + at, sizeof(line) - at, " %s=%.1fK", kGpMetrics[m].mName, avg / 1000.0);
            }
            sGpSum[m] = 0.0;
            sGpFrames[m] = 0;
        }
        if (sDlFrames > 0 && at < int(sizeof(line)) - 80)
        {
            const float n = float(sDlFrames);
            snprintf(line + at, sizeof(line) - at, " dlVerts=%.1fK dlTris=%.1fK batches=%.0f fifoHi=%.0f%%",
                     sDlVerts / n / 1000.0f, sDlTris / n / 1000.0f, sDlBatches / n,
                     sFifoChecks ? 100.0 * sFifoHi / sFifoChecks : 0.0);
        }
        sDlVerts = sDlTris = 0;
        sDlBatches = sDlFrames = 0;
        sFifoChecks = sFifoHi = 0;
        OctLog("%s", line);
    }
}

void GxCountDraw(uint32_t verts, uint32_t tris)
{
    sDlVerts += verts;
    sDlTris += tris;
    sDlBatches++;
    u8 overHi = 0, underLow = 0, readIdle = 0, cmdIdle = 0, brkpt = 0;
    GX_GetGPStatus(&overHi, &underLow, &readIdle, &cmdIdle, &brkpt);
    sFifoChecks++;
    sFifoHi += overHi ? 1 : 0;
}
#else
void GxCountDraw(uint32_t, uint32_t) {}
#endif

// ---- CPU and GPU at once ---------------------------------------------------------------------
// A frame ends by queueing its copy to the screen and a draw-done token, and does NOT wait for
// the GPU: the next frame's game logic runs while the GPU draws this one. The next frame waits
// for it when it starts to draw (GFX_BeginFrame), and only then shows it. Before, the CPU did its
// ~10 ms of logic with the GPU idle and then waited out the GPU's frame: one after the other.
//
// So until then the GPU may still be reading anything the frame used. Display lists, vertex
// arrays and textures freed meanwhile are not freed at once but handed to GxDeferFree, and freed
// once the GPU is done with the frame. (A display list freed under the GPU is the dangerous one:
// free() writes its bookkeeping into the first bytes, which the GPU would then run as commands.)
// Anything that rewrites memory in place that the GPU reads calls GxWaitGpu first.
namespace
{
    bool sFrameInFlight = false;            // a frame's draw-done token queued and not yet waited for
    bool sFlipPending = false;              // a frame handed to the video interface, and the retrace
    uint32_t sFlipRetrace = 0;              // count then: it is on screen once the count moves on

    const uint32_t kMaxDeferred = 512;
    void* sDeferred[kMaxDeferred];
    uint32_t sNumDeferred = 0;

    void FreeDeferred()
    {
        for (uint32_t i = 0; i < sNumDeferred; ++i)
        {
            if (!GxGpuFree(sDeferred[i]))           // (a texture's texels from their region, or the heap's)
            {
                free(sDeferred[i]);
            }
        }
        sNumDeferred = 0;
    }
}

uint32_t OctRetraceCount();     // System_Dolphin.cpp

// The viewport and scissor as GFX_SetViewport / GFX_SetScissor last set them (the scene's, for the forward pass):
// the projected shadow receivers' pass narrows the scissor to where the shadow can fall and puts it back after
static int32_t sCurViewport[4] = { 0, 0, 0, 0 };
static int32_t sCurScissor[4] = { 0, 0, 0, 0 };
static bool sCurViewKnown = false;

void GxWaitGpu()
{
    // Everything queued so far, this frame's commands included. A frame in flight STAYS in flight:
    // GFX_BeginFrame still has to show it (its wait then returns at once). Marked done here, it was
    // never handed to the video interface -- a dropped frame -- and the next one was copied into
    // the framebuffer on screen, torn, on every frame that waited here: all through a long run's
    // hold (ApplyStagedColors) and a sky's change of stars (Texture::ReloadPart).
    GX_DrawDone();
#if PROFILING_ENABLED
    GpMetricsFrameDone();
#endif
    FreeDeferred();
}

void GxDeferFree(void* block)
{
    if (block == nullptr)
    {
        return;
    }

    if (sNumDeferred == kMaxDeferred)
    {
        GxWaitGpu();
    }
    sDeferred[sNumDeferred++] = block;
}

void GFX_Initialize()
{
    LogDebug("GFX_Initialize");

    EngineState* engineState = GetEngineState();
    SystemState* systemState = &engineState->mSystem;
    GXRModeObj* rmode = &systemState->mGxRmode;

    // Alloc fifo
    gGxContext.mGpFifo = memalign(32, DEFAULT_FIFO_SIZE);
    memset(gGxContext.mGpFifo, 0, DEFAULT_FIFO_SIZE);

    GX_Init(gGxContext.mGpFifo, DEFAULT_FIFO_SIZE);

    GX_SetCopyClear({ 0, 0, 0, 0 }, GX_MAX_Z24);


    // other gx setup
    GX_SetViewport(0, 0, rmode->fbWidth, rmode->efbHeight, 0, 1);
    float yscale = GX_GetYScaleFactor(rmode->efbHeight, rmode->xfbHeight);
    uint32_t xfbHeight = GX_SetDispCopyYScale(yscale);
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyDst(rmode->fbWidth, xfbHeight);
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter);
    GX_SetFieldMode(rmode->field_rendering, ((rmode->viHeight == 2 * rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE));
    GX_SetPixelFmt(GX_PF_RGBA6_Z24, GX_ZC_LINEAR);

    GX_SetCullMode(GX_CULL_FRONT);
    GX_CopyDisp(systemState->mFrameBuffers[systemState->mFrameIndex], GX_TRUE);
    GX_SetDispCopyGamma(GX_GM_1_0);

    Mtx view;
    Mtx44 perspective;

    // setup our camera at the origin
    // looking down the -z axis with y up
    guVector cam = { 0.0F, 0.0F, 10.0F },
        up = { 0.0F, 1.0F, 0.0F },
        look = { 0.0F, 0.0F, -1.0F };
    guLookAt(view, &cam, &up, &look);


    // setup our projection matrix
    // this creates a perspective matrix with a view angle of 90,
    // and aspect ratio based on the display resolution
    f32 w = rmode->fbWidth;
    f32 h = rmode->efbHeight;
    guPerspective(perspective, 45, (f32)w / h, 0.1F, 300.0F);
    GX_LoadProjectionMtx(perspective, GX_PERSPECTIVE);

    GX_InvVtxCache();
    GX_InvalidateTexAll();
}

void GFX_Shutdown()
{

}

void GFX_BeginFrame()
{
    SystemState* systemState = &GetEngineState()->mSystem;
    gGxContext.mSceneTexValid = false;  // (the frame copy, GFX_CopySceneColor: this frame's taken anew)
    GxInvalidateTexMtxCache();          // (BindMaterial's UV matrices loaded fresh each frame: GxUtils.cpp)

    if (sFrameInFlight)
    {
        {
            // How long the CPU waits for the GPU to finish the last frame, after its own work on this one.
            SCOPED_FRAME_STAT("GpuWait");
            GX_WaitDrawDone();
        }
        sFrameInFlight = false;
#if PROFILING_ENABLED
        GpMetricsFrameDone();
#endif
        FreeDeferred();

        // Show it. The video interface takes the new framebuffer at the next retrace, so note the
        // count now (with interrupts off, so a retrace cannot fall between the two).
        u32 level;
        _CPU_ISR_Disable(level);
        VIDEO_SetNextFramebuffer(systemState->mFrameBuffers[systemState->mFrameIndex]);
        VIDEO_Flush();
        sFlipRetrace = OctRetraceCount();
        _CPU_ISR_Restore(level);
        sFlipPending = true;
    }

#if PROFILING_ENABLED
    GpMetricsArm();
#endif

    // The GPU's vertex cache cleared once for the frame, ahead of all its draws: the CPU-skinned arrays are rewritten
    // in place each frame (two in turn) and keyed by address there; nothing rewrites one again within the frame, so
    // their draws no longer each clear it (meshes rewritten mid-frame keep their own clears)
    GX_InvVtxCache();

    gGxContext.mWorld = Renderer::Get()->GetCurrentWorld();

    GXRModeObj* rmode = &GetEngineState()->mSystem.mGxRmode;

    SetupLights();

    GX_SetViewport(0, 0, rmode->fbWidth, rmode->efbHeight, 0, 1);

    Mtx44 projection;
    Camera3D* camera = gGxContext.mWorld->GetActiveCamera();

    if (camera != nullptr)
    {
        glm::mat4 camProjection = camera->GetProjectionMatrix();
        memcpy(&projection, &camProjection, sizeof(Mtx44));

        if (camera->GetProjectionMode() == ProjectionMode::ORTHOGRAPHIC)
        {
            GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
            GxSetCullFrustum(false, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        else
        {
            GX_LoadProjectionMtx(projection, GX_PERSPECTIVE);
            // the batches wholly outside this view left out (GxUtils.h): its half-angles' tangents, as the GPU has them
            const float px = fabsf(projection[0][0]), py = fabsf(projection[1][1]);
            GxSetCullFrustum(px > 0.0f && py > 0.0f, (px > 0.0f) ? 1.0f / px : 0.0f, (py > 0.0f) ? 1.0f / py : 0.0f,
                             camera->GetNearZ(), camera->GetFarZ());
        }
    }
    else
    {
        GxSetCullFrustum(false, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    gGxContext.mColorScale = Renderer::Get()->GetColorScale();
    gGxContext.mInvColorScale = Renderer::Get()->GetColorScaleInverse();
    gGxContext.mColorScaleEnum = GX_CS_SCALE_1;
    if (gGxContext.mColorScale == 2.0f)
    {
        gGxContext.mColorScaleEnum = GX_CS_SCALE_2;
    }
    else if (gGxContext.mColorScale == 4.0f)
    {
        gGxContext.mColorScaleEnum = GX_CS_SCALE_4;
    }
}

void GFX_EndFrame()
{
    glm::vec4 clearColor = Renderer::Get()->GetClearColor();
    GXColor gxClear;
    gxClear.r = uint8_t(glm::clamp(clearColor.r * 255.0f, 0.0f, 255.0f));
    gxClear.g = uint8_t(glm::clamp(clearColor.g * 255.0f, 0.0f, 255.0f));
    gxClear.b = uint8_t(glm::clamp(clearColor.b * 255.0f, 0.0f, 255.0f));
    gxClear.a = 0;      // (the frame's alpha starts each frame at 0: the shadow and light volumes mark it, and
                        //  read any other value as a mark -- it's never seen, the copy to the screen drops it)
    GX_SetCopyClear(gxClear, GX_MAX_Z24);

    SystemState* systemState = &GetEngineState()->mSystem;
    systemState->mFrameIndex ^= 1; // flip framebuffer

    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_TRUE);

    // This frame is copied into the framebuffer the last one replaced on screen: wait until it
    // really has (a retrace since it was handed over), or the copy would tear what is showing.
    // This is also what holds the game to one frame a retrace at most.
    if (sFlipPending)
    {
        SCOPED_FRAME_STAT("RetraceWait");
        while (OctRetraceCount() == sFlipRetrace)
        {
            VIDEO_WaitVSync();
        }
        sFlipPending = false;
    }

    GX_CopyDisp(systemState->mFrameBuffers[systemState->mFrameIndex], GX_TRUE);

    // Queue the token and go on without waiting: the next frame's logic runs while the GPU draws
    // this one. GFX_BeginFrame waits for it, and shows it.
    GX_SetDrawDone();
    sFrameInFlight = true;
}

void GFX_BeginScreen(uint32_t screenIndex)
{

}

void GFX_BeginView(uint32_t viewIndex)
{

}

bool GFX_ShouldCullLights()
{
    return false;
}

void GFX_BeginRenderPass(RenderPassId renderPassId)
{
    switch (renderPassId)
    {
    case RenderPassId::Forward:
        PrepareForwardRendering();
        break;
    case RenderPassId::Ui:
        PrepareUiRendering();
        break;
    default:
        break;
    }
}

void GFX_EndRenderPass()
{

}

void GFX_SetPipelineState(PipelineConfig config)
{

}

void GFX_SetViewport(int32_t x, int32_t y, int32_t width, int32_t height, bool handlePrerotation)
{
    GX_SetViewport((float) x, float(y), (float) width, float(height), 0, 1);
    sCurViewport[0] = x; sCurViewport[1] = y; sCurViewport[2] = width; sCurViewport[3] = height;
}

void GFX_SetScissor(int32_t x, int32_t y, int32_t width, int32_t height, bool handlePrerotation)
{
    GX_SetScissor(x, y, width, height);
    sCurScissor[0] = x; sCurScissor[1] = y; sCurScissor[2] = width; sCurScissor[3] = height;
    sCurViewKnown = (width > 0 && height > 0 && sCurViewport[2] > 0 && sCurViewport[3] > 0);
}

glm::mat4 GFX_MakePerspectiveMatrix(float fovyDegrees, float aspectRatio, float zNear, float zFar)
{
    Mtx44 projection;
    guPerspective(projection, fovyDegrees, aspectRatio, zNear, zFar);
    glm::mat4 retMatrix = *reinterpret_cast<glm::mat4*>(&projection);
    return retMatrix;
}

glm::mat4 GFX_MakeOrthographicMatrix(float left, float right, float bottom, float top, float zNear, float zFar)
{
    Mtx44 projection;
    guOrtho(projection, top, bottom, left, right, zNear, zFar);
    glm::mat4 retMatrix = *reinterpret_cast<glm::mat4*>(&projection);
    return retMatrix;
}

void GFX_SetFog(const FogSettings& fogSettings)
{
    Camera3D* camera = gGxContext.mWorld->GetActiveCamera();

    float cameraNear = 0.0f;
    float cameraFar = 100.0f;
    uint8_t fogType = GX_FOG_NONE;

    if (camera)
    {
        cameraNear = camera->GetNearZ();
        cameraFar = camera->GetFarZ();

        if (camera->GetProjectionMode() == ProjectionMode::ORTHOGRAPHIC)
        {
            switch (fogSettings.mDensityFunc)
            {
            case FogDensityFunc::Linear: fogType = GX_FOG_ORTHO_LIN; break;
            case FogDensityFunc::Exponential: fogType = GX_FOG_ORTHO_EXP; break;
            default: break;
            }
        }
        else
        {
            switch (fogSettings.mDensityFunc)
            {
            case FogDensityFunc::Linear: fogType = GX_FOG_PERSP_LIN; break;
            case FogDensityFunc::Exponential: fogType = GX_FOG_PERSP_EXP; break;
            default: break;
            }
        }
    }

    glm::vec4 clampedColor = glm::clamp(fogSettings.mColor, 0.0f, 1.0f);
    GXColor fogColor =
    {
        uint8_t(clampedColor.r * 255.0f),
        uint8_t(clampedColor.g * 255.0f),
        uint8_t(clampedColor.b * 255.0f),
        uint8_t(clampedColor.a * 255.0f)
    };

    // Save off the fog state so that we can enable/disable on a per-material basis if needed.
    gGxContext.mFogType = fogSettings.mEnabled ? fogType : GX_FOG_NONE;
    gGxContext.mFogStartZ = fogSettings.mNear;
    gGxContext.mFogEndZ = fogSettings.mFar;
    gGxContext.mFogNearZ = cameraNear;
    gGxContext.mFogFarZ = cameraFar;
    gGxContext.mFogColor = fogColor;
    // The fog is on for whatever draws next, so say so: the material switch (GxUtils.cpp) only turns it off when this
    // says it's on. Left as the last material of the frame before had it (off), the first unfogged thing drawn -- the
    // sky -- took the fog meant for the fogged ones.
    gGxContext.mApplyFog = true;

    GX_SetFog(
        gGxContext.mFogType,
        gGxContext.mFogStartZ,
        gGxContext.mFogEndZ,
        gGxContext.mFogNearZ,
        gGxContext.mFogFarZ,
        gGxContext.mFogColor);
}

void GFX_DrawLines(const std::vector<Line>& lines)
{

}

void GFX_DrawFullscreen()
{

}

void GFX_ResizeWindow()
{

}

void GFX_Reset()
{

}

Node3D* GFX_ProcessHitCheck(World* world, int32_t x, int32_t y, uint32_t* outInstance)
{
    return nullptr;
}

uint32_t GFX_GetNumViews()
{
    return 1;
}

void GFX_SetFrameRate(int32_t frameRate)
{

}

void GFX_PathTrace()
{

}

void GFX_BeginLightBake()
{

}

void GFX_UpdateLightBake()
{

}

void GFX_EndLightBake()
{

}

bool GFX_IsLightBakeInProgress()
{
    return false;
}

float GFX_GetLightBakeProgress()
{
    return 0.0f;
}

void GFX_EnableMaterials(bool enable)
{

}

void GFX_CopySceneColor()
{
    // The frame so far (the opaque draws, before the translucent ones), halved by the copy's box filter into an
    // RGB565 texture: refraction materials show it, warped (BindMaterial). 320 x 264 is 169 KB, made once.
    GXRModeObj* rmode = &GetEngineState()->mSystem.mGxRmode;
    const uint16_t w = uint16_t(rmode->fbWidth / 2);
    const uint16_t h = uint16_t(rmode->efbHeight / 2);
    if (gGxContext.mSceneTexBuf == nullptr || w != gGxContext.mSceneTexWidth || h != gGxContext.mSceneTexHeight)
    {
        free(gGxContext.mSceneTexBuf);
        gGxContext.mSceneTexBuf = memalign(32, GX_GetTexBufferSize(w, h, GX_TF_RGB565, GX_FALSE, 0));
        gGxContext.mSceneTexWidth = w;
        gGxContext.mSceneTexHeight = h;
        if (gGxContext.mSceneTexBuf == nullptr)
        {
            return;
        }
    }

    // (No anti-aliasing or vertical filter on this copy -- the display copy's -- then back for the frame's.)
    GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
    GX_SetTexCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetTexCopyDst(w, h, GX_TF_RGB565, GX_TRUE);
    GX_CopyTex(gGxContext.mSceneTexBuf, GX_FALSE);
    GX_PixModeSync();
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter);

    GX_InitTexObj(&gGxContext.mSceneTexObj, gGxContext.mSceneTexBuf, w, h, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&gGxContext.mSceneTexObj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_InvalidateTexAll();
    gGxContext.mSceneTexValid = true;
}

void GFX_BeginGpuTimestamp(const char* name)
{

}

void GFX_EndGpuTimestamp(const char* name)
{

}

// QUANTIZED MESHES (GxUtils.cpp, GFX_SetQuantizedMeshes): the mesh's float vertices into the GPU's
// 16-bit / 8-bit forms. False, and nothing changed, where they would not keep their precision, its
// second UV set is in use or it has vertex colours (unless extended: GFX_SetQuantizedMeshesExtended
// keeps them too), or there is no room (then it draws from its floats as ever).
static bool QuantizeStaticMesh(StaticMesh* staticMesh, StaticMeshResource* resource)
{
    const uint32_t n = staticMesh->GetNumVertices();
    const bool extended = GFX_GetQuantizedMeshesExtended();
    const bool hasColor = staticMesh->HasVertexColor();
    if (n == 0 || (hasColor && !extended))
    {
        return false;
    }
    // the float vertices, as either form holds them (colours already in GX's order: they were turned
    // when the mesh was made)
    const uint8_t* base = hasColor ? (const uint8_t*)staticMesh->GetColorVertices() : (const uint8_t*)staticMesh->GetVertices();
    const uint32_t srcStride = hasColor ? sizeof(VertexColor) : sizeof(Vertex);
    const uint32_t offPos = hasColor ? offsetof(VertexColor, mPosition) : offsetof(Vertex, mPosition);
    const uint32_t offNrm = hasColor ? offsetof(VertexColor, mNormal) : offsetof(Vertex, mNormal);
    const uint32_t offUv0 = hasColor ? offsetof(VertexColor, mTexcoord0) : offsetof(Vertex, mTexcoord0);
    const uint32_t offUv1 = hasColor ? offsetof(VertexColor, mTexcoord1) : offsetof(Vertex, mTexcoord1);
    const uint32_t offClr = offsetof(VertexColor, mColor);
    if (base == nullptr)
    {
        return false;
    }
    auto at = [&](uint32_t i, uint32_t off) -> const float* { return (const float*)(base + i * srcStride + off); };

    float posMax = 0.0f, uvMax = 0.0f, uv1Max = 0.0f;
    bool uv1Own = false;
    for (uint32_t i = 0; i < n; ++i)
    {
        const float* p = at(i, offPos);
        const float* t0 = at(i, offUv0);
        const float* t1 = at(i, offUv1);
        for (uint32_t k = 0; k < 3; ++k)
        {
            posMax = fmaxf(posMax, fabsf(p[k]));
        }
        uvMax = fmaxf(uvMax, fmaxf(fabsf(t0[0]), fabsf(t0[1])));
        uv1Max = fmaxf(uv1Max, fmaxf(fabsf(t1[0]), fabsf(t1[1])));
        const bool uv1Zero = (t1[0] == 0.0f && t1[1] == 0.0f);
        const bool uv1Same = (t1[0] == t0[0] && t1[1] == t0[1]);
        if (!uv1Zero && !uv1Same)
        {
            if (!extended)
            {
                return false;                   // a second UV set of its own: kept as floats
            }
            uv1Own = true;                      // (extended: kept as a second set)
        }
    }

    // the most fraction bits that still fit the extent in 16 bits (a margin under 32767); fewer than
    // 8 (more than ~125 units, or UVs past ~125) is too coarse: kept as floats
    const float kFit = 32000.0f;
    int posFrac = 15;
    while (posFrac > 0 && posMax * float(1 << posFrac) > kFit) --posFrac;
    int uvFrac = 15;
    while (uvFrac > 0 && uvMax * float(1 << uvFrac) > kFit) --uvFrac;
    int uv1Frac = 15;
    while (uv1Frac > 0 && uv1Max * float(1 << uv1Frac) > kFit) --uv1Frac;
    if (posFrac < 8 || uvFrac < 8 || (uv1Own && uv1Frac < 8))
    {
        return false;
    }

    // the layout: the 14 bytes, then the second set and the colour where it has them
    const uint32_t uv1At = uv1Own ? kQuantStride : 0;
    const uint32_t clrAt = hasColor ? kQuantStride + (uv1Own ? 4 : 0) : 0;
    const uint32_t stride = kQuantStride + (uv1Own ? 4 : 0) + (hasColor ? 4 : 0);
    uint8_t* q = (uint8_t*)memalign(32, n * stride);
    if (q == nullptr)
    {
        return false;
    }

    const float posScale = float(1 << posFrac), uvScale = float(1 << uvFrac), uv1Scale = float(1 << uv1Frac);
    auto s16 = [](float f) -> int16_t
    {
        f = roundf(f);
        return int16_t(f > 32767.0f ? 32767.0f : (f < -32768.0f ? -32768.0f : f));
    };
    auto s8 = [](float f) -> int8_t
    {
        f = roundf(f);
        return int8_t(f > 127.0f ? 127.0f : (f < -128.0f ? -128.0f : f));
    };
    for (uint32_t i = 0; i < n; ++i)
    {
        const float* p = at(i, offPos);
        const float* nm = at(i, offNrm);
        const float* t0 = at(i, offUv0);
        uint8_t* o = q + i * stride;
        int16_t pos[3] = { s16(p[0] * posScale), s16(p[1] * posScale), s16(p[2] * posScale) };
        int8_t nrm[3] = { s8(nm[0] * 64.0f), s8(nm[1] * 64.0f), s8(nm[2] * 64.0f) };
        int16_t uv[2] = { s16(t0[0] * uvScale), s16(t0[1] * uvScale) };
        memcpy(o, pos, 6);              // (the GameCube is big-endian, as GX reads them)
        memcpy(o + 6, nrm, 3);
        o[9] = 0;
        memcpy(o + 10, uv, 4);
        if (uv1Own)
        {
            const float* t1 = at(i, offUv1);
            int16_t uv1[2] = { s16(t1[0] * uv1Scale), s16(t1[1] * uv1Scale) };
            memcpy(o + uv1At, uv1, 4);
        }
        if (hasColor)
        {
            memcpy(o + clrAt, base + i * srcStride + offClr, 4);    // (its bytes as GX reads them)
        }
    }
    DCFlushRange(q, n * stride);
    GX_InvVtxCache();                   // (a block another mesh was drawn from: see the compact path)

    resource->mQuantVertices = q;
    resource->mPosFrac = uint8_t(posFrac);
    resource->mUvFrac = uint8_t(uvFrac);
    resource->mUv1Frac = uint8_t(uv1Own ? uv1Frac : 0);
    resource->mQuantStride = uint8_t(stride);
    resource->mQuantUv1 = uint8_t(uv1At);
    resource->mQuantClr = uint8_t(clrAt);
    resource->mQuantized = true;
    LogDebug("Mesh %s: quantized (%u vertices, %u bytes each, %d/%d/%d fraction bits)", staticMesh->GetName().c_str(),
             n, stride, posFrac, uvFrac, uv1Own ? uv1Frac : 0);
    return true;
}

// Texture
void GFX_CreateTextureResource(Texture* texture, std::vector<uint8_t>& data)
{
    TextureResource* resource = texture->GetResource();

    GX_InvalidateTexAll();

    if (texture->IsDynamic())
    {
        // Dynamic textures (e.g. video) use raw texel memory instead of a TPL: a
        // GX_TF_RGBA8 buffer, or for YUV textures three GX_TF_I8 planes that TEV
        // converts to RGB when drawn. GFX_SetTextureResourceData() can point them at
        // external memory instead. Clamp wrapping, since sizes needn't be powers of two.
        const uint32_t width = texture->GetWidth();
        const uint32_t height = texture->GetHeight();

        if (texture->IsYuv())
        {
            const uint32_t lumaSize = width * height;
            const uint32_t chromaSize = (width / 2) * (height / 2);
            resource->mDynamicData = SYS_AlignedMalloc(lumaSize, 32);
            resource->mDynamicCb = SYS_AlignedMalloc(chromaSize, 32);
            resource->mDynamicCr = SYS_AlignedMalloc(chromaSize, 32);

            if (resource->mDynamicData == nullptr || resource->mDynamicCb == nullptr || resource->mDynamicCr == nullptr)
            {
                LogError("Failed to allocate %ux%u YUV dynamic texture", width, height);
                GFX_DestroyTextureResource(texture);
                return;
            }

            // Black: Y = 0, Cb = Cr = 128.
            memset(resource->mDynamicData, 0, lumaSize);
            memset(resource->mDynamicCb, 128, chromaSize);
            memset(resource->mDynamicCr, 128, chromaSize);
            DCFlushRange(resource->mDynamicData, lumaSize);
            DCFlushRange(resource->mDynamicCb, chromaSize);
            DCFlushRange(resource->mDynamicCr, chromaSize);
            resource->mDynamicSize = lumaSize;
        }
        else
        {
            resource->mDynamicSize = ((width + 3) & ~3u) * ((height + 3) & ~3u) * 4;
            resource->mDynamicData = SYS_AlignedMalloc(resource->mDynamicSize, 32);

            if (resource->mDynamicData == nullptr)
            {
                LogError("Failed to allocate %u bytes for dynamic texture", resource->mDynamicSize);
                resource->mDynamicSize = 0;
                return;
            }

            memset(resource->mDynamicData, 0, resource->mDynamicSize);
        }

        GFX_SetTextureResourceData(texture, nullptr);

        if (!texture->IsYuv() && data.size() == width * height * 4)
        {
            GFX_UpdateTextureResourcePixels(texture, data.data());
        }
        return;
    }

    // The texels LoadStream read straight into an aligned block, taken as they are (Texture::TakeCookedData);
    // else a block of our own, copied into.
    uint32_t tplSize = 0;
    resource->mTplData = texture->TakeCookedData(tplSize);
    if (resource->mTplData == nullptr)
    {
        tplSize = (uint32_t)data.size();
        resource->mTplData = GxGpuAlloc(tplSize);                    // (GPU memory's own region: GxGpuMem.cpp)
        if (resource->mTplData == nullptr)
        {
            resource->mTplData = SYS_AlignedMalloc(tplSize, 32);
        }

        // Running out of memory here used to be a write through a null pointer: the copy below went
        // ahead regardless and the game died inside memcpy at address 0, which says nothing about what
        // actually went wrong. Say which texture could not be allocated and how big it was, and leave
        // it untextured -- a missing texture is a far better failure than a corrupted heap, and it
        // names the thing to make smaller.
        if (resource->mTplData == nullptr)
        {
            LogError("Texture '%s': could not allocate %u bytes; out of memory.",
                     texture->GetName().c_str(), tplSize);
            return;
        }

        memcpy(resource->mTplData, data.data(), tplSize);
    }
    resource->mTplSize = tplSize;

    TPL_OpenTPLFromMemory(&resource->mTplFile, resource->mTplData, tplSize);
    TPL_GetTexture(&resource->mTplFile, 0, &resource->mGxTexObj);

    //uint32_t fmt = 0;
    //uint16_t width = 0;
    //uint16_t height = 0;
    //TPL_GetTextureInfo(&resource->mTplFile, 0, &fmt, &width, &height);
    //LogDebug("Loaded TPL ----- fmt: %d, w: %d, h: %d", fmt, width, height);

    bool mipmapped = texture->IsMipmapped();
    uint8_t minFilter = GX_LINEAR;
    uint8_t magFilter = GX_LINEAR;
    uint8_t wrap = GX_REPEAT;

    switch (texture->GetFilterType())
    {
    case FilterType::Nearest: minFilter = mipmapped ? GX_NEAR_MIP_LIN : GX_NEAR; magFilter = GX_NEAR; break;
    case FilterType::Linear:
        minFilter = mipmapped ? (GFX_TextureTrilinear(texture) ? GX_LIN_MIP_LIN : GX_LIN_MIP_NEAR) : GX_LINEAR;
        magFilter = GX_LINEAR;
        break;
    default: break;
    }

    switch (texture->GetWrapMode())
    {
    case WrapMode::Clamp: wrap = GX_CLAMP; break;
    case WrapMode::Repeat: wrap = GX_REPEAT; break;
    case WrapMode::Mirror: wrap = GX_MIRROR; break;
    default: break;
    }

    GX_InitTexObjWrapMode(&resource->mGxTexObj, wrap, wrap);
    GX_InitTexObjFilterMode(&resource->mGxTexObj, minFilter, magFilter);

    // anisotropic, if the game asks for it on this one (GFX_SetTextureAnisotropy): it needs the trilinear filter and
    // the LOD worked out along the texture's edges (libogc's GX_InitTexObjMaxAniso)
    const uint8_t aniso = GFX_TextureAnisotropy(texture);
    if (mipmapped && minFilter == GX_LIN_MIP_LIN && aniso >= 2)
    {
        GX_InitTexObjEdgeLOD(&resource->mGxTexObj, GX_ENABLE);
        GX_InitTexObjMaxAniso(&resource->mGxTexObj, aniso >= 4 ? GX_ANISO_4 : GX_ANISO_2);
    }
}

void GFX_DestroyTextureResource(Texture* texture)
{
    TextureResource* resource = texture->GetResource();

    if (texture->IsDynamic())
    {
        void** buffers[3] = { &resource->mDynamicData, &resource->mDynamicCb, &resource->mDynamicCr };
        for (void** buffer : buffers)
        {
            if (*buffer != nullptr)
            {
                GxDeferFree(*buffer);           // the GPU may still be sampling it (GxDeferFree)
                *buffer = nullptr;
            }
        }

        resource->mDynamicSize = 0;
        resource->mGxTexObj = { };
        resource->mGxTexObjCb = { };
        resource->mGxTexObjCr = { };
        return;
    }

    TPL_CloseTPLFile(&resource->mTplFile);

    if (resource->mTplData != nullptr)
    {
        GxDeferFree(resource->mTplData);        // the GPU may still be sampling it (GxDeferFree)
        resource->mTplData = nullptr;
    }

    resource->mGxTexObj = { };
}

void GFX_UpdateTextureResourcePixels(Texture* texture, const uint8_t* rgba8)
{
    TextureResource* resource = texture->GetResource();
    if (resource->mDynamicData == nullptr || rgba8 == nullptr || texture->IsYuv())
    {
        return;
    }

    // In place: the GPU may still be drawing the last frame with these texels.
    GxWaitGpu();

    // GX_TF_RGBA8 stores texels in 4x4 blocks: 16 (A,R) byte pairs, then 16 (G,B)
    // pairs. Texels past the right/bottom edge repeat the edge pixel.
    const uint32_t width = texture->GetWidth();
    const uint32_t height = texture->GetHeight();
    const uint32_t blocksWide = (width + 3) / 4;
    const uint32_t blocksHigh = (height + 3) / 4;
    uint8_t* block = (uint8_t*)resource->mDynamicData;

    for (uint32_t by = 0; by < blocksHigh; ++by)
    {
        for (uint32_t bx = 0; bx < blocksWide; ++bx)
        {
            uint8_t* arPlane = block;
            uint8_t* gbPlane = block + 32;

            for (uint32_t py = 0; py < 4; ++py)
            {
                const uint32_t y = glm::min(by * 4 + py, height - 1);
                const uint8_t* srcRow = rgba8 + y * width * 4;

                for (uint32_t px = 0; px < 4; ++px)
                {
                    const uint32_t x = glm::min(bx * 4 + px, width - 1);
                    const uint8_t* src = srcRow + x * 4;
                    const uint32_t i = (py * 4 + px) * 2;

                    arPlane[i] = src[3];
                    arPlane[i + 1] = src[0];
                    gbPlane[i] = src[1];
                    gbPlane[i + 1] = src[2];
                }
            }

            block += 64;
        }
    }

    DCFlushRange(resource->mDynamicData, resource->mDynamicSize);
    GX_InvalidateTexAll();
}

void GFX_SetTextureResourceData(Texture* texture, uint8_t* const* planes)
{
    TextureResource* resource = texture->GetResource();
    if (resource->mDynamicData == nullptr)
    {
        return;
    }

    // The planes it pointed at go back to their owner (a video's decoder, to be refilled) once this
    // returns, and the GPU may still be drawing the last frame from them.
    GxWaitGpu();

    const uint32_t width = texture->GetWidth();
    const uint32_t height = texture->GetHeight();
    const uint8_t filter = (texture->GetFilterType() == FilterType::Nearest) ? GX_NEAR : GX_LINEAR;

    if (texture->IsYuv())
    {
        void* luma = planes ? planes[0] : resource->mDynamicData;
        void* cb = planes ? planes[1] : resource->mDynamicCb;
        void* cr = planes ? planes[2] : resource->mDynamicCr;

        GX_InitTexObj(&resource->mGxTexObj, luma, width, height, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&resource->mGxTexObj, filter, filter);
        GX_InitTexObj(&resource->mGxTexObjCb, cb, width / 2, height / 2, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&resource->mGxTexObjCb, filter, filter);
        GX_InitTexObj(&resource->mGxTexObjCr, cr, width / 2, height / 2, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&resource->mGxTexObjCr, filter, filter);
    }
    else
    {
        void* texels = planes ? planes[0] : resource->mDynamicData;

        GX_InitTexObj(&resource->mGxTexObj, texels, width, height, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&resource->mGxTexObj, filter, filter);
    }

    GX_InvalidateTexAll();
}

// Material
void GFX_CreateMaterialResource(Material* material)
{

}

void GFX_DestroyMaterialResource(Material* material)
{

}

// StaticMesh
void GFX_CreateStaticMeshResource(StaticMesh* staticMesh, bool hasColor, uint32_t numVertices, void* vertices, uint32_t numIndices, IndexType* indices)
{
    StaticMeshResource* resource = staticMesh->GetResource();

    // We need to rearrange the vertex color data?
    // Apparently dolphin expects rgba reversed
    // TODO: Do this when cooking assets for Dolphin platforms.
    if (hasColor && !staticMesh->HasCompactVertices())     // (a compact array is done below)
    {
        VertexColor* vertices = staticMesh->GetColorVertices();
        for (uint32_t i = 0; i < numVertices; ++i)
        {
            ReverseColorUint32(vertices[i].mColor);
        }
    }
    
    // Compact (opt in, GFX_SetCompactUnlitMeshes): vertex colours, an unlit untextured material,
    // no triangle collision to build from the full arrays. See BindStaticMesh.
    struct CompactVertex { float mX, mY, mZ; uint32_t mColor; };
    if (staticMesh->HasCompactVertices())
    {
        // read compact (StaticMesh::LoadStream): its colours into GX's order, and the array kept
        CompactVertex* compactVerts = (CompactVertex*)staticMesh->GetColorVertices();
        for (uint32_t i = 0; i < numVertices; ++i)
        {
            ReverseColorUint32(compactVerts[i].mColor);
        }
        DCFlushRange(compactVerts, numVertices * sizeof(CompactVertex));
        // The array may be in a block another mesh's array was drawn from (BigBlockCache hands big
        // blocks on), and the compact path of BindStaticMesh does not invalidate the GPU's vertex
        // cache: done here, or a GameCube could draw it with the other mesh's vertices.
        GX_InvVtxCache();
        resource->mColorDisplayList = CreateMeshDisplayList(staticMesh, true, resource->mColorDisplayListSize, true);
        resource->mCompactVertices = staticMesh->TakeVertexArray();
        resource->mCompact = true;
        LogDebug("Mesh %s: compact (%u vertices)", staticMesh->GetName().c_str(), numVertices);
        return;
    }

    bool compact = GFX_GetCompactUnlitMeshes() && hasColor && numVertices > 0 &&
                   GFX_MaterialAllowsCompact(staticMesh->GetMaterial()) &&
                   !staticMesh->IsTriangleCollisionMeshEnabled();

    if (compact)
    {
        CompactVertex* out = (CompactVertex*)memalign(32, numVertices * sizeof(CompactVertex));
        if (out != nullptr)
        {
            const VertexColor* src = staticMesh->GetColorVertices();
            for (uint32_t i = 0; i < numVertices; ++i)
            {
                out[i].mX = src[i].mPosition.x;
                out[i].mY = src[i].mPosition.y;
                out[i].mZ = src[i].mPosition.z;
                out[i].mColor = src[i].mColor;          // already in GX's order (above)
            }
            DCFlushRange(out, numVertices * sizeof(CompactVertex));
            GX_InvVtxCache();                           // (see above)
            resource->mColorDisplayList = CreateMeshDisplayList(staticMesh, true, resource->mColorDisplayListSize, true);
            if (resource->mColorDisplayList != nullptr)
            {
                resource->mCompactVertices = out;
                resource->mCompact = true;
                return;
            }
            free(out);
        }
        // no room to make it compact: the ordinary way below
    }

    if (hasColor)
    {
        resource->mColorDisplayList = CreateMeshDisplayList(staticMesh, true, resource->mColorDisplayListSize);
        // extended (GFX_SetQuantizedMeshesExtended): its colours kept in the quantized array, the
        // colour display list indexing it the same way
        if (GFX_GetQuantizedMeshes() && GFX_GetQuantizedMeshesExtended() && resource->mColorDisplayList != nullptr &&
            !staticMesh->IsTriangleCollisionMeshEnabled() && GFX_QuantizeAllowed(staticMesh))
        {
            QuantizeStaticMesh(staticMesh, resource);
        }
    }
    else
    {
        resource->mDisplayList = CreateMeshDisplayList(staticMesh, false, resource->mDisplayListSize);
        // the display list indexes the vertices the same way either form: quantized after it
        if (staticMesh->HasQuantData())
        {
            // read quantized (cooked so, StaticMesh::LoadStream): the loader's array is drawn from
            if (resource->mDisplayList != nullptr)
            {
                resource->mPosFrac = staticMesh->GetQuantPosFrac();
                resource->mUvFrac = staticMesh->GetQuantUvFrac();
                resource->mQuantVertices = staticMesh->TakeQuantData();
                DCFlushRange(resource->mQuantVertices, numVertices * kQuantStride);
                GX_InvVtxCache();
                resource->mQuantized = true;
            }
        }
        else if (GFX_GetQuantizedMeshes() && resource->mDisplayList != nullptr && !staticMesh->IsTriangleCollisionMeshEnabled() &&
                 GFX_QuantizeAllowed(staticMesh))
        {
            QuantizeStaticMesh(staticMesh, resource);
        }
    }
}

void GFX_DestroyStaticMeshResource(StaticMesh* staticMesh)
{
    StaticMeshResource* resource = staticMesh->GetResource();

    if (resource->mDisplayList != nullptr)
    {
        DestroyMeshDisplayList(resource->mDisplayList);
        resource->mDisplayList = nullptr;
        resource->mDisplayListSize = 0;
    }

    if (resource->mColorDisplayList != nullptr)
    {
        DestroyMeshDisplayList(resource->mColorDisplayList);
        resource->mColorDisplayList = nullptr;
        resource->mColorDisplayListSize = 0;
    }

    if (resource->mCompactVertices != nullptr)
    {
        GxDeferFree(resource->mCompactVertices);    // the GPU may still be reading it (GxDeferFree)
        resource->mCompactVertices = nullptr;
    }
    if (resource->mCompactSpare != nullptr)
    {
        GxDeferFree(resource->mCompactSpare);
        resource->mCompactSpare = nullptr;
    }
    resource->mCompact = false;
    if (resource->mQuantVertices != nullptr)
    {
        GxDeferFree(resource->mQuantVertices);      // the GPU may still be reading it
        resource->mQuantVertices = nullptr;
    }
    resource->mQuantized = false;
    resource->mQuantStride = uint8_t(kQuantStride);
    resource->mQuantUv1 = 0;
    resource->mQuantClr = 0;
    resource->mUv1Frac = 0;
}

// SkeletalMesh
#if OCT_SKELETAL
// A CPU-skinned mesh's triangles as display lists: its index stream never changes (only the skinned vertices the
// indices point into do, through GX_SetArray), yet every draw sent it again a 16-bit write at a time -- four indices
// a corner, ~50,000 writes for a 2,500-vertex character, again for each copy of it (a character's afterimages), its
// cape, its sail, and once more for the projected shadow's caster. As a list the GPU reads the same bytes from
// memory. Written byte by byte, not recorded with GX_BeginDispList: libogc's GX_Begin flushes whatever GX state is
// pending into what it's recording, and a list made after one material's BindMaterial would set that material's
// TEV and texgen counts again at every later call. A primitive is its command byte (GX_TRIANGLESTRIP or
// GX_TRIANGLES, VTXFMT0) and a 16-bit count, then its vertices' indices big-endian; the rest of the last 32 bytes
// GX_NOP (0). The faces go as triangle strips (GxStripFaces, the static meshes' stripper): a list of separate
// triangles has the GPU transform three vertices a triangle, a strip about 1.4 -- the same triangles, the same
// winding, sent in another order. The full list (position, normal, both texture coordinates) and the position-only
// one (the projected shadow's caster) are made with the mesh's resource. Out of memory, the draw goes on sending
// them itself.
//
// GPU skinning of the rigid vertices: most of a character's vertices follow one bone at weight 1, and the GPU can
// put each vertex through a matrix of its own -- an index in the vertex (GX_VA_PTNMTXIDX) to one of its ten
// position/normal matrix pairs (GX_PNMTX0..9). The skinned array then keeps those vertices as the mesh has them
// (SkeletalMesh3D::CpuSkinBlended skins only the rest), and the faces are drawn in batches of at most nine bones:
// slot 0 the model-view (for the vertices the CPU skinned), slots 1-9 model-view x the batch's bones (and the normal
// matrix x them: the GPU-skinned path's matrices), loaded before each batch's list. Every face is in a batch, those
// with a CPU-skinned vertex too: a rigid vertex goes through its bone in every face it's in, so where the two kinds
// meet the edges are the same on both sides. Not for a mesh with morph targets (a morph moves the vertices before
// the bones do), nor under a material whose texgens read the normals as they come some other way than one sphere
// map (the sharp specular's lobes, two sphere-mapped slots: GxSkinRigidPlan), nor for a mesh mostly blended.
// (A real GameCube's GPU hangs on position-only vertices with a matrix index -- Dolphin draws them -- so the
// projected shadow's caster draws the full lists too: the extra attributes go unread with no texgens or lighting.)
// A sphere map (UV_MAP_ENVIRONMENT) reads the normal as the vertex brings it, through GX_TEXMTX2: a rigid vertex
// left in its bind pose would be mapped by its bind-pose normal. Under such a material (a power-up's look) the faces
// go in a second set of batches, of at most seven bones, each vertex with a texture-matrix index too (the sphere
// map's texcoord n: GX_VA_TEXnMTXIDX, the byte after its matrix index, before its position) -- GX_TEXMTX2 + slot x 3:
// slot 0 the plain sphere map (TEXMTX2, LoadEnvTexMtx), slots 1-7 the sphere map x the batch's bones' rotation
// (TEXMTX3-9), as the CPU would have turned those normals (mat3 of the bone, not made unit again). Seven: the GPU's
// 64 rows of matrix memory hold the position matrices (PNMTX0-7: rows 0-23) and the texture matrices (rows 30-59);
// the UV matrices (TEXMTX0/1) and the sphere map stay as BindMaterial and the draw loaded them, and TEXMTX3-9 have
// nothing live in a skinned draw (the sharp specular's lobes, TEXMTX5/6, are loaded by each draw that has them,
// SetupLightMask, and refused here; the projected shadow's receivers load TEXMTX7-9 each, in their own pass). Built
// with the plain set, as the mesh loads: the material can change at any moment, and building them then would be a
// hitch. A tenth or so bigger than the plain set (a byte more a vertex, a few more strip breaks).
#ifndef OCT_GX_RIGID_SKIN
#define OCT_GX_RIGID_SKIN 1
#endif
#ifndef OCT_GX_RIGID_SKIN_ENV
#define OCT_GX_RIGID_SKIN_ENV 1
#endif
static const uint32_t kRigidBones = 9;                  // (a batch's: slots 1-9)
static const uint32_t kRigidEnvBones = 7;               // (a sphere-mapped batch's: slots 1-7, TEXMTX3-9)

struct GxRigidBatch
{
    void* mFull = nullptr;                              // matrix index, position, normal, both texcoords a vertex
    uint32_t mFullSize = 0;                             // (a sphere-mapped one: its texture-matrix index after the
    uint32_t mNumBones = 0;                             //  matrix index)
    uint8_t mBones[kRigidBones] = {};                   // slot 1 + i: bone mBones[i]
};

struct GxSkinLists
{
    void* mFull = nullptr;
    uint32_t mFullSize = 0;
    void* mPos = nullptr;
    uint32_t mPosSize = 0;
    bool mFullTried = false;
    bool mPosTried = false;
    std::vector<GxRigidBatch> mRigid;                   // (none: the CPU skins every vertex)
    std::vector<GxRigidBatch> mRigidEnv;                // (under a sphere map; none: the CPU skins every vertex then)
    std::vector<uint16_t> mBlendedVerts;                // the vertices the CPU skins, in order
    std::vector<uint16_t> mRigidVerts;                  // the rest
};
static std::unordered_map<const SkeletalMesh*, GxSkinLists> sSkinLists;

// (as CpuSkinVertices' one-bone case)
static inline bool IsRigidSkinVertex(const VertexSkinned& v)
{
    return v.mBoneWeights[0] == 1.0f && v.mBoneWeights[1] == 0.0f && v.mBoneWeights[2] == 0.0f &&
           v.mBoneWeights[3] == 0.0f;
}

// A run of faces as strips, kGxStripMaxFaces at a time, kept to be written out
struct GxStripSet
{
    std::vector<uint16_t> mLens;
    std::vector<uint16_t> mVerts;
    std::vector<uint16_t> mSingles;
};

static void StripSkinFaces(const IndexType* faceIdx, uint32_t numFaces, GxStripSet& out)
{
    out.mLens.clear();
    out.mVerts.clear();
    out.mSingles.clear();
    for (uint32_t first = 0; first < numFaces; first += kGxStripMaxFaces)
    {
        const uint32_t faces = (numFaces - first < kGxStripMaxFaces) ? (numFaces - first) : kGxStripMaxFaces;
        const GxStrips s = GxStripFaces(faceIdx + first * 3, faces);
        out.mLens.insert(out.mLens.end(), s.mStripLen, s.mStripLen + s.mNumStrips);
        out.mVerts.insert(out.mVerts.end(), s.mStripVerts, s.mStripVerts + s.mNumStripVerts);
        out.mSingles.insert(out.mSingles.end(), s.mSingles, s.mSingles + s.mNumSingles);
    }
}

// A strip set's list: `perVertex` 16-bit indices a vertex (4: position, normal, both texcoords; 1: position), after
// its matrix index when there's `mtxIdx` (a byte for each of the mesh's vertices), and after that its texture-matrix
// index when `texMtxIdx` (GX_TEXMTX2 + the matrix index: its slot's sphere map). nullptr: out of memory, or no faces
// with any area.
static void* WriteSkinList(const GxStripSet& s, uint32_t perVertex, const uint8_t* mtxIdx, bool texMtxIdx,
                           const char* meshName, uint32_t& outSize)
{
    outSize = 0;
    texMtxIdx = texMtxIdx && (mtxIdx != nullptr);
    const uint32_t vertBytes = perVertex * 2 + ((mtxIdx != nullptr) ? 1 : 0) + (texMtxIdx ? 1 : 0);
    const uint32_t numSingles = uint32_t(s.mSingles.size());
    const uint32_t kPrimVerts = 65535;                  // (GX_Begin's count is 16-bit: 21845 triangles)
    const uint32_t singlePrims = (numSingles + kPrimVerts - 1) / kPrimVerts;
    const uint32_t bytes = uint32_t(s.mLens.size()) * 3 + uint32_t(s.mVerts.size()) * vertBytes +
                           singlePrims * 3 + numSingles * vertBytes;
    if (bytes == 0)
        return nullptr;
    const uint32_t size = (bytes + 31) & ~31u;
    uint8_t* list = (uint8_t*)GxGpuAlloc(size);         // (GPU memory's own region: GxGpuMem.cpp)
    if (list == nullptr)
    {
        list = (uint8_t*)memalign(32, size);
    }
    if (list == nullptr)
    {
        LogError("Mesh %s: out of memory for a %u byte skinned display list", meshName, size);
        return nullptr;
    }

    uint8_t* at = list;
    auto prim = [&at](uint8_t type, uint32_t count)
    {
        *at++ = uint8_t(type | (GX_VTXFMT0 & 7));
        *at++ = uint8_t(count >> 8);
        *at++ = uint8_t(count & 0xff);
    };
    auto vert = [&at, perVertex, mtxIdx, texMtxIdx](uint16_t idx)
    {
        if (mtxIdx != nullptr)
            *at++ = mtxIdx[idx];
        if (texMtxIdx)
            *at++ = uint8_t(GX_TEXMTX2 + mtxIdx[idx]);  // (GX's attribute order: PTNMTXIDX, TEXnMTXIDX, POS...)
        for (uint32_t k = 0; k < perVertex; ++k)
        {
            *at++ = uint8_t(idx >> 8);
            *at++ = uint8_t(idx & 0xff);
        }
    };

    uint32_t v = 0;
    for (uint32_t k = 0; k < s.mLens.size(); ++k)
    {
        const uint32_t len = s.mLens[k];
        prim(GX_TRIANGLESTRIP, len);
        for (uint32_t i = 0; i < len; ++i)
            vert(s.mVerts[v++]);
    }
    for (uint32_t first = 0; first < numSingles; first += kPrimVerts)
    {
        const uint32_t count = (numSingles - first < kPrimVerts) ? (numSingles - first) : kPrimVerts;
        prim(GX_TRIANGLES, count);
        for (uint32_t i = first; i < first + count; ++i)
            vert(s.mSingles[i]);
    }
    while (at < list + size)
        *at++ = 0;                                      // (GX_NOP)

    DCFlushRange(list, size);                           // (the GPU reads it from memory, not the CPU's cache)
    outSize = size;
    return list;
}

static void* BuildSkinList(SkeletalMesh* mesh, bool posOnly, uint32_t& outSize)
{
    outSize = 0;
    const uint32_t numFaces = mesh->GetNumFaces();
    const IndexType* indices = mesh->GetIndices();
    if (numFaces == 0 || indices == nullptr)
        return nullptr;

    GxStripSet strips;
    StripSkinFaces(indices, numFaces, strips);
    return WriteSkinList(strips, posOnly ? 1 : 4, nullptr, false, mesh->GetName().c_str(), outSize);
}

// The mesh's full skinned list, made now if it hasn't been tried (nullptr: send the indices as before)
static void* GetSkinList(SkeletalMesh* mesh, bool posOnly, uint32_t& outSize)
{
    GxSkinLists& lists = sSkinLists[mesh];
    if (posOnly)
    {
        if (!lists.mPosTried)
        {
            lists.mPos = BuildSkinList(mesh, true, lists.mPosSize);
            lists.mPosTried = true;
        }
        outSize = lists.mPosSize;
        return lists.mPos;
    }
    if (!lists.mFullTried)
    {
        lists.mFull = BuildSkinList(mesh, false, lists.mFullSize);
        lists.mFullTried = true;
    }
    outSize = lists.mFullSize;
    return lists.mFull;
}

static void FreeRigidBatchSet(std::vector<GxRigidBatch>& set)
{
    for (GxRigidBatch& batch : set)
    {
        GxDeferFree(batch.mFull);                       // (the GPU may still be drawing the last frame from them)
    }
    set.clear();
}

static void FreeRigidBatches(GxSkinLists& lists)
{
    FreeRigidBatchSet(lists.mRigid);
    FreeRigidBatchSet(lists.mRigidEnv);
    lists.mBlendedVerts.clear();
    lists.mRigidVerts.clear();
}

// A face's bones (its rigid vertices'), and the lowest of them (256: no rigid vertex, any batch takes it)
struct GxFaceBones { uint8_t mBones[3]; uint32_t mNum; uint32_t mLowest; };

// One set of the mesh's rigid batches: each face (in `order`) into the first batch with room for its bones, at most
// `maxBones` a batch; `env`: each vertex's texture-matrix index too (a sphere map's batches). False: out of memory
// (what was made of the set freed).
static bool MakeRigidBatchSet(SkeletalMesh* mesh, const std::vector<GxFaceBones>& faceBones,
                              const std::vector<uint32_t>& order, uint32_t maxBones, bool env,
                              std::vector<GxRigidBatch>& out)
{
    const uint32_t numVerts = mesh->GetNumVertices();
    const IndexType* indices = mesh->GetIndices();
    const VertexSkinned* verts = mesh->GetVertices().data();

    // Each face into the first batch with room for its bones
    struct Batch { uint8_t mBones[kRigidBones]; uint32_t mNum; std::vector<uint32_t> mFaces; };
    std::vector<Batch> batches;
    for (uint32_t f : order)
    {
        const GxFaceBones& fb = faceBones[f];
        Batch* into = nullptr;
        for (Batch& batch : batches)
        {
            uint32_t extra = 0;
            for (uint32_t k = 0; k < fb.mNum; ++k)
            {
                bool have = false;
                for (uint32_t j = 0; j < batch.mNum; ++j)
                    have = have || (batch.mBones[j] == fb.mBones[k]);
                extra += have ? 0 : 1;
            }
            if (batch.mNum + extra <= maxBones)
            {
                into = &batch;
                break;
            }
        }
        if (into == nullptr)
        {
            batches.push_back(Batch());
            into = &batches.back();
            into->mNum = 0;
        }
        for (uint32_t k = 0; k < fb.mNum; ++k)
        {
            bool have = false;
            for (uint32_t j = 0; j < into->mNum; ++j)
                have = have || (into->mBones[j] == fb.mBones[k]);
            if (!have)
                into->mBones[into->mNum++] = fb.mBones[k];
        }
        into->mFaces.push_back(f);
    }

    // Each batch's lists: its faces in the mesh's own order (then stripped), each vertex's matrix index its bone's
    // slot (x 3: the matrices' row in the GPU's memory), 0 for a vertex the CPU skins
    std::vector<uint8_t> mtxIdx(numVerts, 0);
    std::vector<IndexType> faceIdx;
    GxStripSet strips;
    out.resize(batches.size());
    for (uint32_t i = 0; i < batches.size(); ++i)
    {
        Batch& batch = batches[i];
        std::sort(batch.mFaces.begin(), batch.mFaces.end());
        faceIdx.clear();
        for (uint32_t f : batch.mFaces)
        {
            for (uint32_t c = 0; c < 3; ++c)
            {
                const IndexType idx = indices[f * 3 + c];
                faceIdx.push_back(idx);
                const VertexSkinned& v = verts[idx];
                uint32_t slot = 0;
                for (uint32_t j = 0; j < batch.mNum && IsRigidSkinVertex(v); ++j)
                    slot = (batch.mBones[j] == v.mBoneIndices[0]) ? j + 1 : slot;
                mtxIdx[idx] = uint8_t(slot * 3);
            }
        }
        StripSkinFaces(faceIdx.data(), uint32_t(batch.mFaces.size()), strips);

        GxRigidBatch& set = out[i];
        set.mNumBones = batch.mNum;
        memcpy(set.mBones, batch.mBones, sizeof(set.mBones));
        const bool any = !strips.mLens.empty() || !strips.mSingles.empty();
        set.mFull = WriteSkinList(strips, 4, mtxIdx.data(), env, mesh->GetName().c_str(), set.mFullSize);
        if (any && set.mFull == nullptr)
        {
            FreeRigidBatchSet(out);
            return false;
        }
    }
    return true;
}

// The mesh's rigid batches (above), if it's one for them: the plain set, and the sphere map's
static void BuildRigidBatches(SkeletalMesh* mesh, GxSkinLists& lists)
{
    const uint32_t numVerts = mesh->GetNumVertices();
    const uint32_t numFaces = mesh->GetNumFaces();
    const IndexType* indices = mesh->GetIndices();
    const VertexSkinned* verts = mesh->GetVertices().data();
    if (mesh->GetNumMorphTargets() > 0 || numFaces == 0 || indices == nullptr || verts == nullptr)
        return;

    for (uint32_t i = 0; i < numVerts; ++i)
        (IsRigidSkinVertex(verts[i]) ? lists.mRigidVerts : lists.mBlendedVerts).push_back(uint16_t(i));
    if (lists.mRigidVerts.size() * 2 < numVerts)
    {
        FreeRigidBatches(lists);                        // (mostly blended: little to gain)
        return;
    }

    // Each face's bones, and the faces in order of their lowest, so a part's faces come together
    std::vector<GxFaceBones> faceBones(numFaces);
    std::vector<uint32_t> order(numFaces);
    for (uint32_t f = 0; f < numFaces; ++f)
    {
        GxFaceBones& fb = faceBones[f];
        fb.mNum = 0;
        fb.mLowest = 256;                               // (no rigid vertex: any batch takes it)
        for (uint32_t c = 0; c < 3; ++c)
        {
            const VertexSkinned& v = verts[indices[f * 3 + c]];
            if (!IsRigidSkinVertex(v))
                continue;
            const uint8_t b = v.mBoneIndices[0];
            bool have = false;
            for (uint32_t k = 0; k < fb.mNum; ++k)
                have = have || (fb.mBones[k] == b);
            if (!have)
                fb.mBones[fb.mNum++] = b;
            fb.mLowest = (b < fb.mLowest) ? b : fb.mLowest;
        }
        order[f] = f;
    }
    std::stable_sort(order.begin(), order.end(),
                     [&faceBones](uint32_t a, uint32_t b) { return faceBones[a].mLowest < faceBones[b].mLowest; });

    if (!MakeRigidBatchSet(mesh, faceBones, order, kRigidBones, false, lists.mRigid))
    {
        FreeRigidBatches(lists);                        // (out of memory: the CPU skins it all, as before)
        return;
    }
    // (out of memory for these: the CPU skins every vertex under a sphere map, as before)
    if (OCT_GX_RIGID_SKIN_ENV)
        MakeRigidBatchSet(mesh, faceBones, order, kRigidEnvBones, true, lists.mRigidEnv);

    uint32_t plainBytes = 0, envBytes = 0;
    for (const GxRigidBatch& batch : lists.mRigid)
        plainBytes += batch.mFullSize;
    for (const GxRigidBatch& batch : lists.mRigidEnv)
        envBytes += batch.mFullSize;
    LogDebug("Mesh %s: GPU rigid skinning, %u of %u vertices; %u batches (%u bytes), sphere-mapped %u (%u bytes)",
             mesh->GetName().c_str(), uint32_t(lists.mRigidVerts.size()), numVerts, uint32_t(lists.mRigid.size()),
             plainBytes, uint32_t(lists.mRigidEnv.size()), envBytes);
}

static void FreeSkinLists(const SkeletalMesh* mesh)
{
    auto it = sSkinLists.find(mesh);
    if (it == sSkinLists.end())
        return;
    GxDeferFree(it->second.mFull);                      // (the GPU may still be drawing the last frame from them)
    GxDeferFree(it->second.mPos);
    FreeRigidBatches(it->second);
    sSkinLists.erase(it);
}

// The rigid batches of a component's mesh, when its skinned array (or the one it draws: a parent's) keeps the rigid
// vertices for them this frame
static const GxSkinLists* GetRigidLists(SkeletalMesh3D* comp, SkeletalMesh* mesh)
{
    if (!comp->IsSkinnedRigidOnGpu())
        return nullptr;
    auto it = sSkinLists.find(mesh);
    return (it != sSkinLists.end() && !it->second.mRigid.empty()) ? &it->second : nullptr;
}

// Each batch: its bones' matrices into slots 1-9 (normalMtx: the normal matrices too, for a draw that reads normals;
// envMtx, the sphere map's batches: the sphere map x each bone's rotation into GX_TEXMTX2 + its slot x 3), then its
// list. Slot 0 -- the model-view (and the plain sphere map, TEXMTX2), for the vertices the CPU skinned -- the caller's.
static void DrawRigidBatches(const std::vector<GxRigidBatch>& batches, SkeletalMesh3D* comp, const Mtx modelView,
                             const Mtx* normalMtx, const Mtx* envMtx = nullptr)
{
    for (const GxRigidBatch& batch : batches)
    {
        void* list = batch.mFull;
        if (list == nullptr)
            continue;                                   // (only faces with no area)
        for (uint32_t s = 0; s < batch.mNumBones; ++s)
        {
            Mtx bone, fullTransform;
            glm::mat4 boneSrc = glm::transpose(comp->GetBoneTransform(int32_t(batch.mBones[s])));
            memcpy(bone, &boneSrc, sizeof(float) * 4 * 3);
            c_guMtxConcat(modelView, bone, fullTransform);
            GX_LoadPosMtxImm(fullTransform, GX_PNMTX0 + (s + 1) * 3);
            if (normalMtx != nullptr)
            {
                Mtx normalTransform;
                c_guMtxConcat(*normalMtx, bone, normalTransform);
                GX_LoadNrmMtxImm(normalTransform, GX_PNMTX0 + (s + 1) * 3);
            }
            if (envMtx != nullptr)
            {
                // (the bone's rotation-scale alone: the texgen takes the normal with a 1 after it, and the move
                //  would slide the map)
                Mtx rot, envTransform;
                memcpy(rot, bone, sizeof(Mtx));
                rot[0][3] = rot[1][3] = rot[2][3] = 0.0f;
                c_guMtxConcat(*envMtx, rot, envTransform);
                GX_LoadTexMtxImm(envTransform, GX_TEXMTX2 + (s + 1) * 3, GX_TG_MTX3x4);
            }
        }
        GX_CallDispList(list, batch.mFullSize);
    }
    GX_SetCurrentMtx(GX_PNMTX0);                        // (the draws after send no index: the model-view slot)
}

// A material's texgens that read the normals as the vertices bring them (BindMaterial): a rigid vertex left in its
// bind pose would be mapped by its bind-pose normal. Asked as BindMaterial would, or more (a slot it would skip). Its
// sphere-mapped slots: one takes the sphere map's batches (each vertex its own matrix), more the CPU skinning every
// vertex -- as the sharp specular's lobes (their matrices, TEXMTX5/6, the lights' and not a bone's).
static uint32_t MaterialEnvSlots(MaterialLite* material)
{
    uint32_t slots = 0;
    for (uint32_t i = 0; i < 4; ++i)
    {
        if (material->GetUvMap(i) == UV_MAP_ENVIRONMENT)
            slots++;
    }
    return slots;
}

static bool MaterialSpecLobes(MaterialLite* material)
{
    return material->GetSpecular() > 0.0f && material->IsSharpSpecular() &&
           material->GetShadingModel() != ShadingModel::Unlit;
}

bool GxSkinRigidPlan(SkeletalMesh3D* component, const uint16_t*& blended, uint32_t& numBlended,
                     const uint16_t*& rigid, uint32_t& numRigid)
{
#if !OCT_GX_RIGID_SKIN
    return false;
#endif
    SkeletalMesh* mesh = component->GetSkeletalMesh();
    if (mesh == nullptr || !IsCpuSkinningRequired(component))
        return false;
    auto it = sSkinLists.find(mesh);
    if (it == sSkinLists.end() || it->second.mRigid.empty())
        return false;

    MaterialLite* material = Material::AsLite(component->GetMaterial());
    if (material == nullptr)
        material = Renderer::Get()->GetDefaultMaterial();
    if (material == nullptr || MaterialSpecLobes(material))
        return false;
    const uint32_t envSlots = MaterialEnvSlots(material);
    if (envSlots > 1 || (envSlots == 1 && it->second.mRigidEnv.empty()))
        return false;

    const GxSkinLists& lists = it->second;
    blended = lists.mBlendedVerts.data();
    numBlended = uint32_t(lists.mBlendedVerts.size());
    rigid = lists.mRigidVerts.data();
    numRigid = uint32_t(lists.mRigidVerts.size());
    return true;
}

void GxFlushSkinnedVertices(const CpuSkinnedVertex* vertices, const uint16_t* which, uint32_t count)
{
    // a run of neighbours at a time (a part's vertices come together), one sync at the end
    uint32_t i = 0;
    while (i < count)
    {
        uint32_t j = i + 1;
        while (j < count && uint32_t(which[j]) == uint32_t(which[j - 1]) + 1)
            ++j;
        DCFlushRangeNoSync((void*)(vertices + which[i]), (j - i) * uint32_t(sizeof(CpuSkinnedVertex)));
        i = j;
    }
    _sync();
}

void GFX_CreateSkeletalMeshResource(SkeletalMesh* skeletalMesh, uint32_t numVertices, VertexSkinned* vertices, uint32_t numIndices, IndexType* indices)
{
    // The mesh's own vertices out of the data cache, once, now they're loaded: a CPU-skinned draw reads its texture
    // coordinates straight from them (the skinned arrays keep only positions and normals: CpuSkinnedVertex), and
    // nothing writes them again (BindSkeletalMesh, the GPU-skinned draw, flushes them each time as ever)
    if (vertices != nullptr && numVertices > 0)
        DCFlushRange(vertices, numVertices * uint32_t(sizeof(VertexSkinned)));

    // its skinned lists now, with the loading (not a hitch the first time it's drawn) -- for a mesh skinned on the CPU
    FreeSkinLists(skeletalMesh);
    if (skeletalMesh->GetNumBones() > MAX_GPU_BONES && skeletalMesh->GetNumFaces() > 0)
    {
        GxSkinLists& lists = sSkinLists[skeletalMesh];
        GxStripSet strips;
        StripSkinFaces(skeletalMesh->GetIndices(), skeletalMesh->GetNumFaces(), strips);
        lists.mFull = WriteSkinList(strips, 4, nullptr, false, skeletalMesh->GetName().c_str(), lists.mFullSize);
        lists.mPos = WriteSkinList(strips, 1, nullptr, false, skeletalMesh->GetName().c_str(), lists.mPosSize);
        lists.mFullTried = true;
        lists.mPosTried = true;
        if (OCT_GX_RIGID_SKIN)
            BuildRigidBatches(skeletalMesh, lists);
    }
}

void GFX_DestroySkeletalMeshResource(SkeletalMesh* skeletalMesh)
{
    FreeSkinLists(skeletalMesh);
}
#endif

// Whether the draw just bound (BindMaterial) reads its vertices' normals: lit, or a texgen from them (a sphere map,
// the sharp specular's lobes). Unlit with neither -- most effects: glints, puffs, wakes, afterimages -- the normal
// matrix (an inverse, a transpose, a load into the GPU) went unread; the GPU's lighting is off and no texgen asks.
static inline bool GxDrawReadsNormals(MaterialLite* material)
{
    return material->GetShadingModel() != ShadingModel::Unlit || gGxContext.mEnvMapBound || gGxContext.mSpecTexBound;
}

// StaticMeshComp
void GFX_CreateStaticMeshCompResource(StaticMesh3D* staticMeshComp)
{

}

void GFX_DestroyStaticMeshCompResource(StaticMesh3D* staticMeshComp)
{

}

void GFX_UpdateStaticMeshCompResourceColors(StaticMesh3D* staticMeshComp)
{

}

void GFX_DrawStaticMeshComp(StaticMesh3D* staticMeshComp, StaticMesh* meshOverride)
{
    StaticMesh* mesh = meshOverride ? meshOverride : staticMeshComp->GetStaticMesh();

    if (mesh != nullptr)
    {
        StaticMeshResource* meshResource = mesh->GetResource();

        bool hasBakedLighting = staticMeshComp->HasBakedLighting();
        bool hasInstanceColors = staticMeshComp->HasInstanceColors();
        bool hasColor = mesh->HasVertexColor() || hasInstanceColors;
        
        uint32_t* instanceColors = nullptr;
        if (hasInstanceColors)
        {
            instanceColors = staticMeshComp->GetInstanceColors().data();
        }

        BindStaticMesh(mesh, instanceColors);

        MaterialLite* material = Material::AsLite(staticMeshComp->GetMaterial());

        if (material == nullptr)
        {
            material = Renderer::Get()->GetDefaultMaterial();
            OCT_ASSERT(material != nullptr);
        }

        BindMaterial(material, hasColor, hasBakedLighting, !meshResource->mCompact);

        Mtx model;
        Mtx view;
        Mtx modelView;

        glm::mat4 modelSrc = glm::transpose(staticMeshComp->GetRenderTransform());
        glm::mat4 viewSrc = glm::transpose(gGxContext.mWorld->GetActiveCamera()->GetViewMatrix());

        memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
        memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
        c_guMtxConcat(view, model, modelView);

        GX_LoadPosMtxImm(modelView, GX_PNMTX0);
        Mtx cullModelView;                      // (kept: modelView becomes the normal matrix below)
        memcpy(cullModelView, modelView, sizeof(Mtx));
        if (material->IsRefract())
        {
            GxLoadScreenTexMtx(staticMeshComp->GetRenderTransform());
        }

        gGxContext.mObjectViewPos = glm::vec3(modelView[0][3], modelView[1][3], modelView[2][3]);
        if (GxDrawReadsNormals(material))
        {
            Mtx modelViewInv;
            guMtxInverse(modelView, modelViewInv);
            guMtxTranspose(modelViewInv, modelView);
            GX_LoadNrmMtxImm(modelView, GX_PNMTX0);
            LoadEnvTexMtx(modelView);
        }

        SetupLightMask(material->GetShadingModel(), staticMeshComp->GetLightingChannels(), hasBakedLighting);
        SetupLightingChannels();

        if (hasColor)
        {
            // Allow lazily creating display lists to convserve memory unless needed.
            // This scenario can happen when a static mesh asset has no vertex colors, but it
            // is being used by a component that has instance colors for baked lighting.
            if (meshResource->mColorDisplayList == nullptr)
            {
                meshResource->mColorDisplayList = CreateMeshDisplayList(mesh, true, meshResource->mColorDisplayListSize);
            }

            CallMeshDisplayListCulled(meshResource->mColorDisplayList, meshResource->mColorDisplayListSize, cullModelView);
        }
        else
        {
            CallMeshDisplayListCulled(meshResource->mDisplayList, meshResource->mDisplayListSize, cullModelView);
        }

        if (material->GetVertexColorMode() == VertexColorMode::TextureBlend)
        {
            // Reset swap tables used for texture blending.
            GX_SetTevSwapMode(0, GX_TEV_SWAP0, GX_TEV_SWAP0);
            GX_SetTevSwapMode(1, GX_TEV_SWAP0, GX_TEV_SWAP0);
            GX_SetTevSwapMode(2, GX_TEV_SWAP0, GX_TEV_SWAP0);
        }
    }
}

// SkeletalMeshComp
#if OCT_SKELETAL
void GFX_CreateSkeletalMeshCompResource(SkeletalMesh3D* skeletalMeshComp)
{

}

void GFX_DestroySkeletalMeshCompResource(SkeletalMesh3D* skeletalMeshComp)
{

}

void GFX_ReallocateSkeletalMeshCompVertexBuffer(SkeletalMesh3D* skeletalMeshComp, uint32_t numVertices)
{

}

void GFX_UpdateSkeletalMeshCompVertexBuffer(SkeletalMesh3D* skeletalMeshComp, const std::vector<CpuSkinnedVertex>& skinnedVertices)
{
    // The CPU-skinned vertices out of the data cache, once, as they're written (CpuSkinVertices, and the array's
    // first fill): the draws that read them -- the mesh, its shadow caster, children drawing its skin (a character's
    // afterimages) -- no longer each flush the whole array again (~65 KB for a character, up to 7 times a frame)
    if (!skinnedVertices.empty())
        DCFlushRange((void*)skinnedVertices.data(), uint32_t(skinnedVertices.size() * sizeof(CpuSkinnedVertex)));
}

void GFX_DrawSkeletalMeshComp(SkeletalMesh3D* skeletalMeshComp)
{
    SkeletalMesh* mesh = skeletalMeshComp->GetSkeletalMesh();

    if (mesh != nullptr)
    {
        bool cpuSkinned = IsCpuSkinningRequired(skeletalMeshComp);
        // (its rigid vertices put through their bones by the GPU this frame: GxSkinLists)
        const GxSkinLists* rigid = cpuSkinned ? GetRigidLists(skeletalMeshComp, mesh) : nullptr;
        if (cpuSkinned)
        {
            CpuSkinnedVertex* vertices = skeletalMeshComp->GetSkinnedVertices();
            uint32_t numVertices = skeletalMeshComp->GetNumSkinnedVertices();
            if (vertices == nullptr || numVertices < mesh->GetNumVertices())
            {
                return;                         // (no array of its own this frame: SkeletalMesh3D lets a sharing
            }                                   //  child's go -- drawn from it, the GPU would read past its end)
            const VertexSkinned* meshVerts = mesh->GetVertices().data();

            GX_ClearVtxDesc();
            if (rigid != nullptr)
                GX_SetVtxDesc(GX_VA_PTNMTXIDX, GX_DIRECT);    // (each vertex's matrix: in the lists)
            GX_SetVtxDesc(GX_VA_POS, GX_INDEX16);
            GX_SetVtxDesc(GX_VA_NRM, GX_INDEX16);
            GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX16);
            GX_SetVtxDesc(GX_VA_TEX1, GX_INDEX16);

            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);

            // (positions and normals the skinned array's; the texture coordinates, which the bones never move, the
            //  mesh's own vertices' -- the same index into both)
            GX_SetArray(GX_VA_POS, &vertices[0].mPosition, sizeof(CpuSkinnedVertex));
            GX_SetArray(GX_VA_NRM, &vertices[0].mNormal, sizeof(CpuSkinnedVertex));
            GX_SetArray(GX_VA_TEX0, (void*)&meshVerts[0].mTexcoord0, sizeof(VertexSkinned));
            GX_SetArray(GX_VA_TEX1, (void*)&meshVerts[0].mTexcoord1, sizeof(VertexSkinned));
            // (flushed when skinned: GFX_UpdateSkeletalMeshCompVertexBuffer, and the mesh's once, when it's created:
            //  GFX_CreateSkeletalMeshResource; the vertex cache cleared at the frame's start, GFX_BeginFrame --
            //  nothing rewrites a skinned array between)
            (void)numVertices;
        }
        else
        {
            BindSkeletalMesh(mesh);
        }

        MaterialLite* material = Material::AsLite(skeletalMeshComp->GetMaterial());

        if (material == nullptr)
        {
            material = Renderer::Get()->GetDefaultMaterial();
            OCT_ASSERT(material != nullptr);
        }

        BindMaterial(material, false, false);

        Mtx model;
        Mtx view;
        Mtx modelView;

        glm::mat4 modelSrc = glm::transpose(skeletalMeshComp->GetRenderTransform());
        glm::mat4 viewSrc = glm::transpose(gGxContext.mWorld->GetActiveCamera()->GetViewMatrix());

        memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
        memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
        c_guMtxConcat(view, model, modelView);

        Mtx modelViewInv;
        Mtx normalMtx;
        gGxContext.mObjectViewPos = glm::vec3(modelView[0][3], modelView[1][3], modelView[2][3]);
        const bool readsNormals = !cpuSkinned || GxDrawReadsNormals(material);
        if (readsNormals)
        {
            guMtxInverse(modelView, modelViewInv);
            guMtxTranspose(modelViewInv, normalMtx);

            // GPU skinning: the texgen reads the bind-pose normal, so a sphere map follows the
            // component's rotation but not its bones'.
            LoadEnvTexMtx(normalMtx);
        }

        if (cpuSkinned)
        {
            // Only need to set up a single position/normal matrix pair
            GX_LoadPosMtxImm(modelView, GX_PNMTX0);
            if (readsNormals)
            {
                GX_LoadNrmMtxImm(normalMtx, GX_PNMTX0);
            }
        }
        else
        {
            // Need to set up one position/normal matrix pair per bone.
            uint32_t numBones = skeletalMeshComp->GetNumBones();
            for (uint32_t i = 0; i < numBones; ++i)
            {
                Mtx fullTransform;
                Mtx bone;
                glm::mat4 boneSrc = glm::transpose(skeletalMeshComp->GetBoneTransform(i));
                memcpy(bone, &boneSrc, sizeof(float) * 4 * 3);
                c_guMtxConcat(modelView, bone, fullTransform);
                GX_LoadPosMtxImm(fullTransform, GX_PNMTX0 + i*3);

                Mtx normalTransform;
                c_guMtxConcat(normalMtx, bone, normalTransform);
                GX_LoadNrmMtxImm(normalTransform, GX_PNMTX0 + i*3);
            }
        }

        SetupLightMask(material->GetShadingModel(), skeletalMeshComp->GetLightingChannels(), false);
        SetupLightingChannels();

        // GX_Begin's vertex count is a u16, so a primitive tops out at 65535 vertices --
        // 21845 triangles. Anything larger wrapped silently and the GP read the surplus
        // vertex data as commands (see CreateMeshDisplayList for the same fix).
        const uint32_t numFaces = mesh->GetNumFaces();
        const uint32_t kMaxFacesPerBatch = 21845;
        const uint32_t numBatches = (numFaces + kMaxFacesPerBatch - 1) / kMaxFacesPerBatch;

        const uint16_t* indices = mesh->GetIndices();

        if (cpuSkinned)
        {
            if (rigid != nullptr)
            {
                // Under a sphere map (one texcoord at most: GxSkinRigidPlan) its batches: each vertex's texture
                // matrix for that texcoord in the lists (GX_VA_TEXnMTXIDX), out of the format again after. (A sphere
                // map bound: readsNormals, the normal matrix made.)
                const uint32_t envCoords = GxBoundEnvTexCoords();
                if (envCoords != 0 && (envCoords & (envCoords - 1)) == 0 && !rigid->mRigidEnv.empty())
                {
                    uint32_t n = 0;
                    while ((envCoords & (1u << n)) == 0)
                        ++n;
                    Mtx env;
                    GxEnvTexMtx(normalMtx, env);
                    GX_SetVtxDesc(GX_VA_TEX0MTXIDX + n, GX_DIRECT);
                    DrawRigidBatches(rigid->mRigidEnv, skeletalMeshComp, modelView, &normalMtx, &env);
                    GX_SetVtxDesc(GX_VA_TEX0MTXIDX + n, GX_NONE);
                }
                else
                {
                    DrawRigidBatches(rigid->mRigid, skeletalMeshComp, modelView, readsNormals ? &normalMtx : nullptr);
                }
                return;
            }
            uint32_t listSize = 0;
            void* list = GetSkinList(mesh, false, listSize);
            if (list != nullptr)
            {
                GX_CallDispList(list, listSize);
                return;
            }
        }

        for (uint32_t batch = 0; batch < numBatches; ++batch)
        {
        const uint32_t firstFace = batch * kMaxFacesPerBatch;
        const uint32_t batchFaces = (numFaces - firstFace < kMaxFacesPerBatch)
                                  ? (numFaces - firstFace)
                                  : kMaxFacesPerBatch;

        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, uint16_t(batchFaces * 3));

        if (cpuSkinned)
        {
            for (uint32_t i = firstFace; i < firstFace + batchFaces; ++i)
            {
                GX_Position1x16(indices[i * 3 + 0]);
                GX_Normal1x16(indices[i * 3 + 0]);
                GX_TexCoord1x16(indices[i * 3 + 0]);
                GX_TexCoord1x16(indices[i * 3 + 0]);

                GX_Position1x16(indices[i * 3 + 1]);
                GX_Normal1x16(indices[i * 3 + 1]);
                GX_TexCoord1x16(indices[i * 3 + 1]);
                GX_TexCoord1x16(indices[i * 3 + 1]);

                GX_Position1x16(indices[i * 3 + 2]);
                GX_Normal1x16(indices[i * 3 + 2]);
                GX_TexCoord1x16(indices[i * 3 + 2]);
                GX_TexCoord1x16(indices[i * 3 + 2]);
            }
        }
        else
        {
            const VertexSkinned* verts = mesh->GetVertices().data();

            for (uint32_t i = firstFace; i < firstFace + batchFaces; ++i)
            {
                uint8_t bone0 = 3 * verts[indices[i * 3 + 0]].mBoneIndices[0];
                uint8_t bone1 = 3 * verts[indices[i * 3 + 1]].mBoneIndices[0];
                uint8_t bone2 = 3 * verts[indices[i * 3 + 2]].mBoneIndices[0];

                GX_MatrixIndex1x8(bone0);
                GX_Position1x16(indices[i * 3 + 0]);
                GX_Normal1x16(indices[i * 3 + 0]);
                GX_TexCoord1x16(indices[i * 3 + 0]);
                GX_TexCoord1x16(indices[i * 3 + 0]);

                GX_MatrixIndex1x8(bone1);
                GX_Position1x16(indices[i * 3 + 1]);
                GX_Normal1x16(indices[i * 3 + 1]);
                GX_TexCoord1x16(indices[i * 3 + 1]);
                GX_TexCoord1x16(indices[i * 3 + 1]);

                GX_MatrixIndex1x8(bone2);
                GX_Position1x16(indices[i * 3 + 2]);
                GX_Normal1x16(indices[i * 3 + 2]);
                GX_TexCoord1x16(indices[i * 3 + 2]);
                GX_TexCoord1x16(indices[i * 3 + 2]);
            }
        }

        GX_End();
        }
    }
}

bool GFX_IsCpuSkinningRequired(SkeletalMesh3D* skeletalMeshComp)
{
    return IsCpuSkinningRequired(skeletalMeshComp);
}
#endif

// ShadowMeshComp
void GFX_DrawShadowMeshComp(ShadowMesh3D* shadowMeshComp)
{
    StaticMesh* mesh = shadowMeshComp->GetStaticMesh();

    if (mesh != nullptr)
    {
        BindStaticMesh(mesh, nullptr);

        // Shading
        gGxContext.mLighting.mEnabled = false;
        gGxContext.mLighting.mColorChannel = false;

        glm::vec4 shadowColor = gGxContext.mWorld->GetShadowColor();
        GX_SetChanMatColor(GX_COLOR0A0, { uint8_t(shadowColor.r * 255.0f),
                                            uint8_t(shadowColor.g * 255.0f),
                                            uint8_t(shadowColor.b * 255.0f),
                                            uint8_t(shadowColor.a * 255.f) });

        // No texcoords here, so no indirect stage may be left reading one (a warp material's).
        GxResetIndirect();
        GX_SetNumTexGens(0);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

        GX_SetNumTevStages(1);

        gGxContext.mLighting.mMaterialSrc = GX_SRC_REG;

        // Matrices
        Mtx model;
        Mtx view;
        Mtx modelView;

        glm::mat4 modelSrc = glm::transpose(shadowMeshComp->GetRenderTransform());
        glm::mat4 viewSrc = glm::transpose(gGxContext.mWorld->GetActiveCamera()->GetViewMatrix());

        memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
        memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
        c_guMtxConcat(view, model, modelView);

        GX_LoadPosMtxImm(modelView, GX_PNMTX0);

        Mtx modelViewInv;
        gGxContext.mObjectViewPos = glm::vec3(modelView[0][3], modelView[1][3], modelView[2][3]);
        guMtxInverse(modelView, modelViewInv);
        guMtxTranspose(modelViewInv, modelView);
        GX_LoadNrmMtxImm(modelView, GX_PNMTX0);

        SetupLightingChannels();

        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_TRUE);

        // (1) Back faces
        GX_SetZMode(GX_TRUE, GX_GREATER, GX_FALSE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_FALSE);
        GX_SetAlphaUpdate(GX_TRUE);
        GX_SetCullMode(GX_CULL_BACK); // Reverse triangle winding
        CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);

        // (2) Front faces. Each pixel's mark is cleared as it is darkened (a constant destination alpha of
        // 0 written with the colour), so a pixel seen through several overlapping volumes -- the planks of a
        // pier, each its own -- is darkened once, to the shadow colour, not once per volume to near black.
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_DSTALPHA, GX_BL_INVDSTALPHA, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(GX_TRUE);
        GX_SetDstAlpha(GX_ENABLE, 0);
        GX_SetCullMode(GX_CULL_FRONT); // Reverse triangle winding
        CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);
        GX_SetDstAlpha(GX_DISABLE, 0);

        // (3) Clear alpha channel
        GX_SetZMode(GX_FALSE, GX_LEQUAL, GX_FALSE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ZERO, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_FALSE);
        GX_SetAlphaUpdate(GX_TRUE);
        GX_SetCullMode(GX_CULL_FRONT); // Reverse triangle winding
        CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);
    }
}

// LightVolume3D: a light's volume, as the shadow volumes above but adding a colour where they darken. Three passes over
// the frame's destination alpha, which is 0 everywhere when they draw (the frame is cleared to it, materials never
// write it, and each volume clears what it marked):
//   (1) back faces, depth test greater: the volume's strength written to alpha where its far side is behind the seen
//       surface -- surfaces inside it, and those in front of it;
//   (2) front faces, depth test less-or-equal: where its near side is in front of the surface too (so the surface is
//       inside), the colour times that alpha added to what's there, and the alpha set back to 0 as it's lit;
//   (3) front faces, no depth test: every other mark (a surface in front of the volume) cleared.
// With the camera inside the volume its near side is behind the camera, so (2) is instead its back faces with no depth
// test: each mark is a surface inside, lit and cleared, and nothing is left for (3). Several volumes, nested or
// overlapping, each add their own: steps where they nest, brighter where lamps meet. No fog on the colour.
void GFX_DrawLightVolumeComp(LightVolume3D* lightVolumeComp)
{
    StaticMesh* mesh = lightVolumeComp->GetStaticMesh();
    Camera3D* camera = gGxContext.mWorld->GetActiveCamera();

    if (mesh != nullptr && camera != nullptr)
    {
        BindStaticMesh(mesh, nullptr);

        // Shading: its colour and strength, unlit, from the channel's material register
        gGxContext.mLighting.mEnabled = false;
        gGxContext.mLighting.mColorChannel = false;

        const glm::vec4 color = lightVolumeComp->GetColor();
        auto toU8 = [](float v) { return uint8_t(glm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        GX_SetChanMatColor(GX_COLOR0A0, { toU8(color.r), toU8(color.g), toU8(color.b), toU8(color.a) });

        // No texcoords here, so no indirect stage may be left reading one (a warp material's).
        GxResetIndirect();
        GX_SetNumTexGens(0);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

        GX_SetNumTevStages(1);

        gGxContext.mLighting.mMaterialSrc = GX_SRC_REG;

        // Matrices
        Mtx model;
        Mtx view;
        Mtx modelView;

        glm::mat4 modelSrc = glm::transpose(lightVolumeComp->GetRenderTransform());
        glm::mat4 viewSrc = glm::transpose(camera->GetViewMatrix());

        memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
        memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
        c_guMtxConcat(view, model, modelView);

        GX_LoadPosMtxImm(modelView, GX_PNMTX0);

        Mtx modelViewInv;
        gGxContext.mObjectViewPos = glm::vec3(modelView[0][3], modelView[1][3], modelView[2][3]);
        guMtxInverse(modelView, modelViewInv);
        guMtxTranspose(modelViewInv, modelView);
        GX_LoadNrmMtxImm(modelView, GX_PNMTX0);

        SetupLightingChannels();

        // No fog on the light's colour; recorded, so the next material that wants fog turns it back on
        if (gGxContext.mFogType != GX_FOG_NONE && gGxContext.mApplyFog)
        {
            GX_SetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0, 0, 0, 0 });
            gGxContext.mApplyFog = false;
        }

        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_TRUE);

        // The camera inside (its bounding sphere, with a margin for the near plane cutting the near side away)
        static const float kInsideMargin = 0.5f;   // m
        const Bounds bounds = lightVolumeComp->GetBounds();
        const bool inside = glm::distance(camera->GetWorldPosition(), bounds.mCenter) < bounds.mRadius + kInsideMargin;

        // (1) Back faces: mark
        GX_SetZMode(GX_TRUE, GX_GREATER, GX_FALSE);
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_FALSE);
        GX_SetAlphaUpdate(GX_TRUE);
        GX_SetCullMode(GX_CULL_BACK); // Reverse triangle winding
        CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);

        // (2) Light the marks: the colour times the mark's alpha added, the alpha written back to 0
        if (inside)
        {
            GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
            GX_SetCullMode(GX_CULL_BACK); // (its back faces again: the near side is behind the camera)
        }
        else
        {
            GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
            GX_SetCullMode(GX_CULL_FRONT); // Reverse triangle winding
        }
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_DSTALPHA, GX_BL_ONE, GX_LO_CLEAR);
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(GX_TRUE);
        GX_SetDstAlpha(GX_ENABLE, 0);
        CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);
        GX_SetDstAlpha(GX_DISABLE, 0);

        // (3) Clear the marks left (surfaces in front of the volume)
        if (!inside)
        {
            GX_SetZMode(GX_FALSE, GX_LEQUAL, GX_FALSE);
            GX_SetBlendMode(GX_BM_BLEND, GX_BL_ZERO, GX_BL_ZERO, GX_LO_CLEAR);
            GX_SetColorUpdate(GX_FALSE);
            GX_SetAlphaUpdate(GX_TRUE);
            GX_SetCullMode(GX_CULL_FRONT); // Reverse triangle winding
            CallMeshDisplayList(mesh->GetResource()->mDisplayList, mesh->GetResource()->mDisplayListSize);
        }
    }
}

// Projected shadows (a silhouette rendered into a texture and projected). Each frame the casters are drawn from an orthographic
// camera straight above them -- one flat grey over white -- into a corner of the EFB, copied into an I8 texture
// (which clears that corner again), and that texture is then laid straight down onto the receivers: each is drawn
// again with its texture coordinates generated from its position through the same camera, multiplying what is
// already there (white leaves it, grey darkens it), only where it is the nearest surface (equal depth). The camera
// is fitted to the casters each frame, so the texture is spent on them alone and stays crisp at a small size.
// For every caster wherever it is, as the Vulkan renderer's (e106e097): the casters in groups -- each into the first
// group whose box its own box fits in (a character and what it wears or carries; a small one beside a big one), else
// a group of its own -- up to twelve, each its own silhouette (drawn in the same corner in turn, copied out before the
// next) in its own texture and its own camera over its first caster. Each receiver under a group's box is drawn once
// for it; where two groups meet, both darken it (each pass multiplies what the last left). One box for all, over the
// first caster, lost any caster away from it, or laid its silhouette on the first's ground. One group: the draws as
// before, a character alone unchanged.
static const uint32_t kProjShadowRes = 128;
static const uint32_t kMaxProjShadows = 12;   // (a character, the bird prince and a crew of six: seven groups
                                              //  and more; four a row of the EFB corner, three rows at most)
struct GxProjShadow
{
    void* mTex = nullptr;                       // (kProjShadowRes square, I8: made the first time a frame needs this
    GXTexObj mTexObj;                           //  many groups, then kept -- 16 KB each, 192 KB for all twelve)
    Mtx mView;
    float mHalf = 1.0f;
    glm::vec3 mCenter = { 0.0f, 0.0f, 0.0f };
    float mTop = 0.0f;
    float mCut = 0.0f;                          // (the highest it falls on: its first caster's range, else its feet)
    float mLow = 0.0f;                          // (and the lowest, where its first caster has a range: mHasLow)
    bool mHasLow = false;
    std::vector<SkeletalMesh3D*> mCasters;      // (cleared each frame, its room kept: no allocation once grown)
};
static GxProjShadow sProjShadows[kMaxProjShadows];
static uint32_t sNumProjShadows = 0;            // (the groups drawn this frame, each with its texture filled)
// The shadow only on what's no higher than the caster's feet and this, and not on what faces down -- as the Vulkan
// receiver (ProjShadowReceiver.frag): laid straight down, it landed on anything in the column, a block over a
// character's head and the underside of what he stands on. A caster with a shadow range (SkeletalMesh3D::
// SetShadowRange) has its own highest and lowest instead: the floor under the platform it stands on left out too.
// GX has no shader: each test is a texture coordinate generated from the receiver (its world height, its world
// normal's y) on a step texture -- black on one side of its middle, white on the other, sampled nearest -- added over
// the shadow, so white where the test fails.
static const float kProjShadowAboveFeet = 0.3f;
static void* sProjShadowStep = nullptr;
static GXTexObj sProjShadowStepObj;

static void ProjShadowLoadMtx(const glm::mat4& m, Mtx out)
{
    glm::mat4 t = glm::transpose(m);
    memcpy(out, &t, sizeof(float) * 4 * 3);
}

static void ProjShadowDrawCaster(SkeletalMesh3D* skeletalMeshComp, const Mtx view)
{
    SkeletalMesh* mesh = skeletalMeshComp->GetSkeletalMesh();
    if (mesh == nullptr)
        return;

    bool cpuSkinned = IsCpuSkinningRequired(skeletalMeshComp);
#if OCT_SKELETAL
    const GxSkinLists* rigid = cpuSkinned ? GetRigidLists(skeletalMeshComp, mesh) : nullptr;
#endif
    if (cpuSkinned)
    {
        CpuSkinnedVertex* vertices = skeletalMeshComp->GetSkinnedVertices();
        uint32_t numVertices = skeletalMeshComp->GetNumSkinnedVertices();
        if (vertices == nullptr || numVertices < mesh->GetNumVertices())
        {
            return;                             // (no array of its own this frame: as GFX_DrawSkeletalMeshComp)
        }

        GX_ClearVtxDesc();
#if OCT_SKELETAL
        if (rigid != nullptr)
        {
            // the main draw's lists and format: matrix index, position, normal, both texcoords (position-only
            // vertices with a matrix index hang a real GameCube's GPU)
            GX_SetVtxDesc(GX_VA_PTNMTXIDX, GX_DIRECT);
            GX_SetVtxDesc(GX_VA_NRM, GX_INDEX16);
            GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX16);
            GX_SetVtxDesc(GX_VA_TEX1, GX_INDEX16);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
            // (the texture coordinates the mesh's own: as GFX_DrawSkeletalMeshComp)
            const VertexSkinned* meshVerts = mesh->GetVertices().data();
            GX_SetArray(GX_VA_NRM, &vertices[0].mNormal, sizeof(CpuSkinnedVertex));
            GX_SetArray(GX_VA_TEX0, (void*)&meshVerts[0].mTexcoord0, sizeof(VertexSkinned));
            GX_SetArray(GX_VA_TEX1, (void*)&meshVerts[0].mTexcoord1, sizeof(VertexSkinned));
        }
#endif
        GX_SetVtxDesc(GX_VA_POS, GX_INDEX16);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GX_SetArray(GX_VA_POS, &vertices[0].mPosition, sizeof(CpuSkinnedVertex));
        (void)numVertices;              // (flushed when skinned; the vertex cache cleared at the frame's start)
    }
    else
    {
        BindSkeletalMesh(mesh);
    }

    Mtx model, modelView;
    ProjShadowLoadMtx(skeletalMeshComp->GetRenderTransform(), model);
    c_guMtxConcat(view, model, modelView);

    if (cpuSkinned)
    {
        GX_LoadPosMtxImm(modelView, GX_PNMTX0);
    }
    else
    {
        uint32_t numBones = skeletalMeshComp->GetNumBones();
        for (uint32_t i = 0; i < numBones; ++i)
        {
            Mtx bone, fullTransform;
            ProjShadowLoadMtx(skeletalMeshComp->GetBoneTransform(i), bone);
            c_guMtxConcat(modelView, bone, fullTransform);
            GX_LoadPosMtxImm(fullTransform, GX_PNMTX0 + i * 3);
        }
    }

#if OCT_SKELETAL
    if (cpuSkinned)
    {
        if (rigid != nullptr)
        {
            DrawRigidBatches(rigid->mRigid, skeletalMeshComp, modelView, nullptr);   // (the plain set: no texgens)
            return;
        }
        uint32_t listSize = 0;
        void* list = GetSkinList(mesh, true, listSize);
        if (list != nullptr)
        {
            GX_CallDispList(list, listSize);
            return;
        }
    }
#endif

    const uint32_t numFaces = mesh->GetNumFaces();
    const uint32_t kMaxFacesPerBatch = 21845;
    const uint16_t* indices = mesh->GetIndices();
    const VertexSkinned* verts = mesh->GetVertices().data();

    for (uint32_t firstFace = 0; firstFace < numFaces; firstFace += kMaxFacesPerBatch)
    {
        const uint32_t batchFaces = (numFaces - firstFace < kMaxFacesPerBatch) ? (numFaces - firstFace) : kMaxFacesPerBatch;
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, uint16_t(batchFaces * 3));
        for (uint32_t i = firstFace; i < firstFace + batchFaces; ++i)
        {
            for (uint32_t c = 0; c < 3; ++c)
            {
                uint16_t idx = indices[i * 3 + c];
                if (cpuSkinned)
                {
                    GX_Position1x16(idx);
                }
                else
                {
                    // BindSkeletalMesh's format: the matrix index, then position, normal and both texcoords.
                    GX_MatrixIndex1x8(uint8_t(3 * verts[idx].mBoneIndices[0]));
                    GX_Position1x16(idx);
                    GX_Normal1x16(idx);
                    GX_TexCoord1x16(idx);
                    GX_TexCoord1x16(idx);
                }
            }
        }
        GX_End();
    }
}

void GFX_RenderProjectedShadowMap(const std::vector<SkeletalMesh3D*>& casters)
{
    sNumProjShadows = 0;
    for (GxProjShadow& ps : sProjShadows)
        ps.mCasters.clear();
    Camera3D* camera = gGxContext.mWorld ? gGxContext.mWorld->GetActiveCamera() : nullptr;
    if (casters.empty() || camera == nullptr)
        return;

    if (sProjShadowStep == nullptr)
    {
        // 8 x 4 I8 (one tile, rows of 8): black left of s = 0.5, white from it
        uint8_t* step = (uint8_t*)memalign(32, 32);
        if (step == nullptr)
            return;
        for (uint32_t i = 0; i < 32; ++i)
            step[i] = ((i % 8) < 4) ? 0 : 255;
        DCFlushRange(step, 32);
        sProjShadowStep = step;
        GX_InitTexObj(&sProjShadowStepObj, step, 8, 4, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjLOD(&sProjShadowStepObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    }

    // The groups (the Vulkan renderer's rule): a caster worn by another caster -- a cape, a parachute, anything under
    // it in the scene -- goes with the one it's on, the group's box grown to hold it (one silhouette, one grey: a
    // second group over a parachute wider than its wearer's box darkened the floor twice where they met). The others
    // each into the first group whose box their own box fits in (a small one walked up to a big one joins it; never
    // the other way, cut off by the small one's box), else a group of its own -- its camera over it, looking straight
    // down, its view half the size of the caster's bounds each way (the bounds hold it in every pose). Past twelve, a
    // caster in none: no shadow.
    auto wornBy = [&casters](SkeletalMesh3D* caster) -> SkeletalMesh3D*
    {
        SkeletalMesh3D* top = nullptr;
        for (Node* n = caster->GetParent(); n != nullptr; n = n->GetParent())
        {
            for (SkeletalMesh3D* c : casters)
                top = (c == n) ? c : top;
        }
        return top;
    };
    auto boxOf = [](SkeletalMesh3D* caster, glm::vec3& p, float& radius, float& half)
    {
        p = caster->GetWorldPosition();
        Bounds b = caster->GetBounds();
        radius = (caster->GetBoundsRadiusOverride() > 0.0f) ? caster->GetBoundsRadiusOverride() : b.mRadius;
        half = glm::max(0.25f, radius * 0.5f);
    };

    uint32_t numGroups = 0;
    for (SkeletalMesh3D* caster : casters)
    {
        if (wornBy(caster) != nullptr)
            continue;                               // (with its wearer's group, below)
        glm::vec3 p;
        float radius, half;
        boxOf(caster, p, radius, half);
        GxProjShadow* group = nullptr;
        for (uint32_t g = 0; g < numGroups; ++g)
        {
            GxProjShadow& ps = sProjShadows[g];
            float room = ps.mHalf + 0.01f - half;
            if (room >= 0.0f && fabsf(p.x - ps.mCenter.x) <= room && fabsf(p.z - ps.mCenter.z) <= room)
            {
                group = &ps;
                break;
            }
        }

        if (group == nullptr)
        {
            if (numGroups == kMaxProjShadows)
                continue;

            GxProjShadow& ps = sProjShadows[numGroups];
            if (ps.mTex == nullptr)
            {
                // (kept once made: the GPU samples it every frame after; never freed, so nothing for GxDeferFree)
                uint32_t size = GX_GetTexBufferSize(kProjShadowRes, kProjShadowRes, GX_TF_I8, GX_FALSE, 0);
                ps.mTex = memalign(32, size);
                if (ps.mTex == nullptr)
                    continue;                       // (no room: this caster without a shadow, the slot tried again)
                DCFlushRange(ps.mTex, size);        // (memory the CPU used before: no dirty line of it written back
                                                    //  over the GPU's copy later)
                GX_InitTexObj(&ps.mTexObj, ps.mTex, kProjShadowRes, kProjShadowRes, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
                GX_InitTexObjLOD(&ps.mTexObj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
            }
            group = &ps;
            numGroups++;
            group->mHalf = half;
            group->mCenter = p;
            group->mTop = p.y + radius;
            float low = 0.0f, high = 0.0f;
            group->mHasLow = caster->GetShadowRange(low, high);
            group->mCut = group->mHasLow ? high : p.y + kProjShadowAboveFeet;
            group->mLow = low;
        }

        group->mCasters.push_back(caster);
    }

    // the worn ones: into their wearer's group, its box grown round them (across: its middle moved, its height -- the
    // wearer's feet, the shadow's cut -- kept)
    for (SkeletalMesh3D* caster : casters)
    {
        SkeletalMesh3D* wearer = wornBy(caster);
        if (wearer == nullptr)
            continue;
        GxProjShadow* group = nullptr;
        for (uint32_t g = 0; g < numGroups && group == nullptr; ++g)
        {
            for (SkeletalMesh3D* c : sProjShadows[g].mCasters)
                group = (c == wearer) ? &sProjShadows[g] : group;
        }
        if (group == nullptr)
            continue;                               // (its wearer had no room for a shadow: nor does it)
        glm::vec3 p;
        float radius, half;
        boxOf(caster, p, radius, half);
        const float x0 = glm::min(group->mCenter.x - group->mHalf, p.x - half);
        const float x1 = glm::max(group->mCenter.x + group->mHalf, p.x + half);
        const float z0 = glm::min(group->mCenter.z - group->mHalf, p.z - half);
        const float z1 = glm::max(group->mCenter.z + group->mHalf, p.z + half);
        group->mCenter.x = 0.5f * (x0 + x1);
        group->mCenter.z = 0.5f * (z0 + z1);
        group->mHalf = 0.5f * glm::max(x1 - x0, z1 - z0);
        group->mTop = glm::max(group->mTop, p.y + radius);
        group->mCasters.push_back(caster);
    }

    // each group's camera, over the middle of its box
    for (uint32_t g = 0; g < numGroups; ++g)
    {
        GxProjShadow& ps = sProjShadows[g];
        guVector eye = { ps.mCenter.x, ps.mCenter.y + 20.0f, ps.mCenter.z };
        guVector up = { 0.0f, 0.0f, -1.0f };
        guVector look = { ps.mCenter.x, ps.mCenter.y, ps.mCenter.z };
        guLookAt(ps.mView, &eye, &up, &look);
    }
    if (numGroups == 0)
        return;

    // The corner of the EFB (the frame's first draws: the last frame's display copy cleared it all).
    GxResetIndirect();
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    gGxContext.mLighting.mEnabled = false;
    gGxContext.mLighting.mColorChannel = false;
    gGxContext.mLighting.mMaterialSrc = GX_SRC_REG;
    SetupLightingChannels();
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0, 0, 0, 0 });
    gGxContext.mApplyFog = false;

    // The casters in one grey: as dark as the world's shadow colour says (its colour, by its alpha).
    glm::vec4 sc = gGxContext.mWorld->GetShadowColor();
    glm::vec3 g = glm::mix(glm::vec3(1.0f), glm::vec3(sc), glm::clamp(sc.a, 0.0f, 1.0f));
    const GXColor grey = { uint8_t(g.r * 255.0f), uint8_t(g.g * 255.0f), uint8_t(g.b * 255.0f), 255 };

    // No copy filter on the copies (the display copy's vertical filter would soften them).
    GXRModeObj* rmode = &GetEngineState()->mSystem.mGxRmode;
    GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);

    // Each group its own square of the EFB's corner, side by side (four a row): all of them white first, in one quad,
    // then each group's casters into its own, then each copied into its texture. (One square drawn and copied a
    // group at a time drew the second group's white quad straight after the first's casters -- their per-vertex
    // matrix indices -- and on a real GameCube that quad came out nowhere: the second texture all the copy's black
    // clear. Dolphin drew it.)
    const uint32_t kCols = 4;
    const uint32_t cols = (numGroups < kCols) ? numGroups : kCols;
    const uint32_t rows = (numGroups + kCols - 1) / kCols;
    Mtx44 proj;
    Mtx ident;
    guMtxIdentity(ident);

    // all the squares white (no shadow), their borders kept white (clamped, nothing smears off an edge)
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetViewport(0, 0, kProjShadowRes * cols, kProjShadowRes * rows, 0, 1);
    GX_SetScissor(0, 0, kProjShadowRes * cols, kProjShadowRes * rows);
    guOrtho(proj, 1.0f, -1.0f, -1.0f, 1.0f, 0.0f, 2.0f);
    GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);
    GX_LoadPosMtxImm(ident, GX_PNMTX0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetChanMatColor(GX_COLOR0A0, { 255, 255, 255, 255 });
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    GX_Position3f32(-1.0f, -1.0f, -1.0f);
    GX_Position3f32(1.0f, -1.0f, -1.0f);
    GX_Position3f32(1.0f, 1.0f, -1.0f);
    GX_Position3f32(-1.0f, 1.0f, -1.0f);
    GX_End();

    // each group's casters into its square, from its own camera
    GX_SetChanMatColor(GX_COLOR0A0, grey);
    for (uint32_t gi = 0; gi < numGroups; ++gi)
    {
        GxProjShadow& ps = sProjShadows[gi];
        const uint32_t x = (gi % kCols) * kProjShadowRes, y = (gi / kCols) * kProjShadowRes;
        GX_SetViewport(float(x), float(y), kProjShadowRes, kProjShadowRes, 0, 1);
        GX_SetScissor(x + 2, y + 2, kProjShadowRes - 4, kProjShadowRes - 4);
        guOrtho(proj, ps.mHalf, -ps.mHalf, -ps.mHalf, ps.mHalf, 0.1f, 200.0f);
        GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);
        GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        for (SkeletalMesh3D* caster : ps.mCasters)
        {
            ProjShadowDrawCaster(caster, ps.mView);
        }
    }
    GX_SetCurrentMtx(GX_PNMTX0);

    // each square into its texture, cleared again as it's copied (the copy's clear: the frame's own clear colour and
    // depth, for the frame drawn over it)
    for (uint32_t gi = 0; gi < numGroups; ++gi)
    {
        GxProjShadow& ps = sProjShadows[gi];
        GX_SetTexCopySrc((gi % kCols) * kProjShadowRes, (gi / kCols) * kProjShadowRes, kProjShadowRes, kProjShadowRes);
        // R8: the red channel copied as it is. An I8 copy goes through the video luma conversion (white comes out
        // 235, black 16), and every receiver under the box was darkened by 235/255 where there was no shadow.
        GX_SetTexCopyDst(kProjShadowRes, kProjShadowRes, GX_CTF_R8, GX_FALSE);
        GX_CopyTex(ps.mTex, GX_TRUE);
    }
    // (once, after all the copies: every texture written before the receivers sample one; the cache keyed by address)
    GX_PixModeSync();
    GX_InvalidateTexAll();
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter);

    // Back to the frame's own camera.
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetViewport(0, 0, rmode->fbWidth, rmode->efbHeight, 0, 1);
    Mtx44 projection;
    glm::mat4 camProjection = camera->GetProjectionMatrix();
    memcpy(&projection, &camProjection, sizeof(Mtx44));
    GX_LoadProjectionMtx(projection, camera->GetProjectionMode() == ProjectionMode::ORTHOGRAPHIC ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);

    sNumProjShadows = numGroups;
}

// The screen rectangle the projected shadow can fall in, the receivers' pass scissored to it: the shadow texture
// covers its group's box across (the caster's middle, half each way) and lays it straight down, so a receiver pixel
// outside that column -- or above the cut, or below the lowest receiver drawn -- is multiplied by white anyway. The
// column's eight corners projected by the camera (as the GPU does: its view, then the projection as GX has it, rows),
// rounded out and kept within the scene's scissor. -1: nothing of it on screen; 0: not scissored (a corner behind
// the camera, or no viewport known); 1: scissored. Before, the receivers' whole visible area was drawn again.
static int ProjShadowScissor(Camera3D* camera, const GxProjShadow& ps, float yLo, float yHi)
{
    if (!sCurViewKnown)
        return 0;
    const glm::mat4 view = camera->GetViewMatrix();
    const glm::mat4 projG = camera->GetProjectionMatrix();
    float p[4][4];
    memcpy(p, &projG, sizeof(p));               // (GFX_BeginFrame loads these bytes as GX's Mtx44: rows)
    const float h = ps.mHalf;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (uint32_t i = 0; i < 8; ++i)
    {
        const glm::vec4 w(ps.mCenter.x + ((i & 1) ? h : -h), (i & 2) ? yHi : yLo,
                          ps.mCenter.z + ((i & 4) ? h : -h), 1.0f);
        const glm::vec4 v = view * w;
        const float cx = p[0][0] * v.x + p[0][1] * v.y + p[0][2] * v.z + p[0][3];
        const float cy = p[1][0] * v.x + p[1][1] * v.y + p[1][2] * v.z + p[1][3];
        const float cw = p[3][0] * v.x + p[3][1] * v.y + p[3][2] * v.z + p[3][3];
        if (cw < 1e-4f)
            return 0;                               // (behind the camera: the whole scissor)
        const float sx = float(sCurViewport[0]) + (cx / cw * 0.5f + 0.5f) * float(sCurViewport[2]);
        const float sy = float(sCurViewport[1]) + (0.5f - cy / cw * 0.5f) * float(sCurViewport[3]);
        x0 = glm::min(x0, sx); x1 = glm::max(x1, sx);
        y0 = glm::min(y0, sy); y1 = glm::max(y1, sy);
    }
    // rounded out (a pixel or two either side), then within the scene's scissor
    const float sx0 = float(sCurScissor[0]), sy0 = float(sCurScissor[1]);
    const float sx1 = sx0 + float(sCurScissor[2]), sy1 = sy0 + float(sCurScissor[3]);
    x0 = glm::max(floorf(x0) - 2.0f, sx0); y0 = glm::max(floorf(y0) - 2.0f, sy0);
    x1 = glm::min(ceilf(x1) + 2.0f, sx1); y1 = glm::min(ceilf(y1) + 2.0f, sy1);
    if (x1 <= x0 || y1 <= y0)
        return -1;
    GX_SetScissor(uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0));
    return 1;
}

void GFX_DrawProjectedShadowReceivers(const std::vector<StaticMesh3D*>& receivers)
{
    Camera3D* camera = gGxContext.mWorld ? gGxContext.mWorld->GetActiveCamera() : nullptr;
    if (sNumProjShadows == 0 || camera == nullptr)
        return;

    Mtx view;
    ProjShadowLoadMtx(camera->GetViewMatrix(), view);

    // the state every group's pass shares (each group then its own texture, matrices and scissor)
    GxResetIndirect();
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX9);
    // (the tests' texture coordinates, 1 on, each receiver's own: its height over the cut, under the lowest, its
    // normal facing down -- each white where it fails)
    GX_LoadTexObj(&sProjShadowStepObj, GX_TEXMAP1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    for (uint32_t i = 1; i <= 3; ++i)
    {
        const uint8_t stage = uint8_t(GX_TEVSTAGE0 + i);
        GX_SetTevOrder(stage, GX_TEXCOORD0 + i, GX_TEXMAP1, GX_COLORNULL);
        GX_SetTevColorIn(stage, GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);   // (what's there + the test)
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    gGxContext.mLighting.mEnabled = false;
    gGxContext.mLighting.mColorChannel = false;
    gGxContext.mLighting.mMaterialSrc = GX_SRC_REG;
    SetupLightingChannels();
    GX_SetChanMatColor(GX_COLOR0A0, { 255, 255, 255, 255 });
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);                 // only where the receiver is what's seen
    GX_SetZCompLoc(GX_TRUE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_DSTCLR, GX_BL_ZERO, GX_LO_CLEAR);   // what's there, times the shadow texture
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetCullMode(GX_CULL_FRONT);
    GX_SetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0, 0, 0, 0 });
    gGxContext.mApplyFog = false;

    // Once a frame, not once a group: each receiver's sphere, and -- the first time a group draws it -- its batches'
    // spheres in the world and whether each is on screen (the same for every group). Kept in arrays that only grow.
    struct RecvPart
    {
        float mX, mY, mZ, mR;
        bool mInView;
    };
    static std::vector<Bounds> sRecvBounds;
    static std::vector<int32_t> sRecvPartsAt;   // (each receiver's first in sRecvParts; -1: not worked out yet)
    static std::vector<RecvPart> sRecvParts;
    const uint32_t numRecv = uint32_t(receivers.size());
    sRecvBounds.resize(numRecv);
    sRecvPartsAt.assign(numRecv, -1);
    sRecvParts.clear();
    for (uint32_t ri = 0; ri < numRecv; ++ri)
    {
        if (receivers[ri]->GetStaticMesh() != nullptr)
            sRecvBounds[ri] = receivers[ri]->GetBounds();
    }

    bool scissored = false;                     // (the scene's scissor narrowed by a group's pass)
    for (uint32_t gi = 0; gi < sNumProjShadows; ++gi)
    {
        GxProjShadow& ps = sProjShadows[gi];   // (GX_LoadTexObj takes it unconst)

        // texture coordinates from the group's camera's view: s across, t down the texture
        Mtx texFromView = { { 0.5f / ps.mHalf, 0.0f, 0.0f, 0.5f },
                            { 0.0f, -0.5f / ps.mHalf, 0.0f, 0.5f },
                            { 0.0f, 0.0f, 0.0f, 1.0f } };
        Mtx texFromWorld;
        c_guMtxConcat(texFromView, ps.mView, texFromWorld);

        const float cut = ps.mCut;          // (the group's first caster's range's top, else its feet: its origin)
        const float reach = ps.mHalf * 1.42f;                     // (the box's corner)

        // the column the shadow can fall in, down to the lowest receiver it reaches: the pass scissored to it. A
        // group with none under its box, or none of it on screen, draws nothing.
        float yLow = cut;
        bool anyReceiver = false;
        for (uint32_t ri = 0; ri < numRecv; ++ri)
        {
            if (receivers[ri]->GetStaticMesh() == nullptr)
                continue;
            const Bounds& b = sRecvBounds[ri];
            float dx = b.mCenter.x - ps.mCenter.x, dz = b.mCenter.z - ps.mCenter.z;
            float r = b.mRadius + reach;
            if (dx * dx + dz * dz > r * r || b.mCenter.y - b.mRadius > ps.mTop ||
                (ps.mHasLow && b.mCenter.y + b.mRadius < ps.mLow))
                continue;
            yLow = glm::min(yLow, b.mCenter.y - b.mRadius);
            anyReceiver = true;
        }
        if (!anyReceiver)
            continue;
        if (ps.mHasLow)
            yLow = glm::max(yLow, ps.mLow);
        const int scissor = ProjShadowScissor(camera, ps, yLow - 0.05f, cut + 0.05f);
        if (scissor < 0)
            continue;
        if (scissor == 0 && scissored)          // (not scissored: the scene's, not the last group's)
        {
            GX_SetScissor(sCurScissor[0], sCurScissor[1], sCurScissor[2], sCurScissor[3]);
            scissored = false;
        }
        scissored = scissored || scissor > 0;

        GX_LoadTexObj(&ps.mTexObj, GX_TEXMAP0);

        for (uint32_t ri = 0; ri < numRecv; ++ri)
        {
            StaticMesh3D* comp = receivers[ri];
            StaticMesh* mesh = comp->GetStaticMesh();
            if (mesh == nullptr)
                continue;
            StaticMeshResource* res = mesh->GetResource();

            // only what lies under the box, and not above the casters' top (nor wholly under the range's lowest)
            const Bounds& b = sRecvBounds[ri];
            float dx = b.mCenter.x - ps.mCenter.x, dz = b.mCenter.z - ps.mCenter.z;
            float r = b.mRadius + reach;
            if (dx * dx + dz * dz > r * r || b.mCenter.y - b.mRadius > ps.mTop ||
                (ps.mHasLow && b.mCenter.y + b.mRadius < ps.mLow))
                continue;

            bool hasInstanceColors = comp->HasInstanceColors();
            bool hasColor = mesh->HasVertexColor() || hasInstanceColors;
            BindStaticMesh(mesh, hasInstanceColors ? comp->GetInstanceColors().data() : nullptr);

            Mtx model, modelView, texMtx;
            ProjShadowLoadMtx(comp->GetRenderTransform(), model);
            c_guMtxConcat(view, model, modelView);
            GX_LoadPosMtxImm(modelView, GX_PNMTX0);
            c_guMtxConcat(texFromWorld, model, texMtx);
            GX_LoadTexMtxImm(texMtx, GX_TEXMTX9, GX_TG_MTX2x4);

            // its world height less the cut, a metre to a texture's width, from the step's middle
            Mtx heightMtx = { { model[1][0], model[1][1], model[1][2], model[1][3] - cut + 0.5f },
                              { 0.0f, 0.0f, 0.0f, 0.5f },
                              { 0.0f, 0.0f, 0.0f, 1.0f } };
            GX_LoadTexMtxImm(heightMtx, GX_TEXMTX8, GX_TG_MTX2x4);
            GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX8);
            uint32_t tests = 1;
            if (ps.mHasLow)
            {
                // the range's lowest less its world height, the same way: under the lowest, past the middle, white
                Mtx lowMtx = { { -model[1][0], -model[1][1], -model[1][2], ps.mLow - model[1][3] + 0.5f },
                               { 0.0f, 0.0f, 0.0f, 0.5f },
                               { 0.0f, 0.0f, 0.0f, 1.0f } };
                GX_LoadTexMtxImm(lowMtx, GX_TEXMTX6, GX_TG_MTX2x4);
                GX_SetTexCoordGen(GX_TEXCOORD1 + tests, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX6);
                ++tests;
            }
            // a compact mesh has no normals: the height test alone
            const bool normals = !res->mCompact;
            if (normals)
            {
                // its world normal's y, made negative (down: past the middle, white); a wall's 0 a hair short of it
                glm::mat3 nm = glm::transpose(glm::inverse(glm::mat3(comp->GetRenderTransform())));
                glm::vec3 ny = glm::vec3(nm[0][1], nm[1][1], nm[2][1]);
                const float len = glm::length(ny);
                ny = (len > 1e-6f) ? ny / len : glm::vec3(0.0f, 1.0f, 0.0f);
                Mtx downMtx = { { -ny.x, -ny.y, -ny.z, 0.49f },
                                { 0.0f, 0.0f, 0.0f, 0.5f },
                                { 0.0f, 0.0f, 0.0f, 1.0f } };
                GX_LoadTexMtxImm(downMtx, GX_TEXMTX7, GX_TG_MTX2x4);
                GX_SetTexCoordGen(GX_TEXCOORD1 + tests, GX_TG_MTX2x4, GX_TG_NRM, GX_TEXMTX7);
                ++tests;
            }
            GX_SetNumTexGens(1 + tests);
            GX_SetNumTevStages(1 + tests);

            if (hasColor && res->mColorDisplayList == nullptr)
                res->mColorDisplayList = CreateMeshDisplayList(mesh, true, res->mColorDisplayListSize);
            void* list = hasColor ? res->mColorDisplayList : res->mDisplayList;
            const uint32_t listSize = hasColor ? res->mColorDisplayListSize : res->mDisplayListSize;

            // only its batches under the box, by the same test as the receiver's own with each batch's sphere (a
            // map-sized mesh's are patches of ground: CreateMeshDisplayList). One outside it would only have been
            // multiplied by the texture's white border (or the tests' white): the picture is the same.
            const uint32_t parts = GxMeshListCount(list, listSize);
            if (sRecvPartsAt[ri] < 0)
            {
                // its batches' spheres in the world, and whether each may be on screen (modelView: the same for
                // every group), worked out the first time a group draws it
                sRecvPartsAt[ri] = int32_t(sRecvParts.size());
                const glm::mat4& rt = comp->GetRenderTransform();
                const float scale = glm::sqrt(glm::max(glm::max(glm::dot(glm::vec3(rt[0]), glm::vec3(rt[0])),
                                                                glm::dot(glm::vec3(rt[1]), glm::vec3(rt[1]))),
                                                       glm::dot(glm::vec3(rt[2]), glm::vec3(rt[2]))));
                for (uint32_t pi = 0; pi < parts; ++pi)
                {
                    float c[3], pr;
                    GxMeshListSphere(list, pi, c, pr);
                    RecvPart part = { 0.0f, 0.0f, 0.0f, 1e30f, GxMeshListPartInView(list, pi, modelView) };
                    if (pr < 1e29f)
                    {
                        const glm::vec4 pc = rt * glm::vec4(c[0], c[1], c[2], 1.0f);
                        part = { pc.x, pc.y, pc.z, pr * scale, part.mInView };
                    }
                    sRecvParts.push_back(part);
                }
            }
            const RecvPart* recvParts = sRecvParts.data() + sRecvPartsAt[ri];
            for (uint32_t pi = 0; pi < parts; ++pi)
            {
                const RecvPart& part = recvParts[pi];
                if (!part.mInView)
                    continue;                   // (wholly off screen: clipped whole after its transform anyway)
                if (part.mR < 1e29f)
                {
                    const float px = part.mX - ps.mCenter.x, pz = part.mZ - ps.mCenter.z;
                    const float pReach = part.mR + reach;
                    if (px * px + pz * pz > pReach * pReach || part.mY - part.mR > ps.mTop ||
                        (ps.mHasLow && part.mY + part.mR < ps.mLow))
                        continue;
                }
                GxCallMeshListPart(list, pi);
            }
        }
    }

    if (scissored)                              // (the scene's scissor back)
        GX_SetScissor(sCurScissor[0], sCurScissor[1], sCurScissor[2], sCurScissor[3]);

    // The draws after this bind their materials again (blend, depth, texgens, TEV); fog comes back with the first
    // material that wants it (BindMaterial, mApplyFog).
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
}

// InstancedMeshComp
#if OCT_INSTANCING
void GFX_DrawInstancedMeshComp(InstancedMesh3D* instancedMeshComp)
{

}
#endif

// TextMeshComp
#if OCT_TEXT3D
void GFX_CreateTextMeshCompResource(TextMesh3D* textMeshComp)
{

}

void GFX_DestroyTextMeshCompResource(TextMesh3D* textMeshComp)
{

}

void GFX_UpdateTextMeshCompVertexBuffer(TextMesh3D* textMeshComp, const std::vector<Vertex>& vertices)
{

}

void GFX_DrawTextMeshComp(TextMesh3D* textMeshComp)
{
    if (textMeshComp->GetNumVisibleCharacters() == 0)
        return;

    const Vertex* vertices = textMeshComp->GetVertices();
    uint32_t numChars = (uint32_t)textMeshComp->GetNumVisibleCharacters();
    uint32_t numVertices = numChars * 6;

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT);

    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);

    // TODO: Are both of these cache functions necessary to call?
    DCFlushRange((void*)vertices, numVertices * sizeof(Vertex));
    GX_InvVtxCache();

    MaterialLite* material = Material::AsLite(textMeshComp->GetMaterial());

    if (material == nullptr)
    {
        material = Renderer::Get()->GetDefaultMaterial();
        OCT_ASSERT(material != nullptr);
    }

    BindMaterial(material, false, false);

    Mtx model;
    Mtx view;
    Mtx modelView;

    glm::mat4 modelSrc = glm::transpose(textMeshComp->GetRenderTransform());
    glm::mat4 viewSrc = glm::transpose(gGxContext.mWorld->GetActiveCamera()->GetViewMatrix());

    memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
    memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
    c_guMtxConcat(view, model, modelView);

    GX_LoadPosMtxImm(modelView, GX_PNMTX0);

    Mtx modelViewInv;
    gGxContext.mObjectViewPos = glm::vec3(modelView[0][3], modelView[1][3], modelView[2][3]);
    guMtxInverse(modelView, modelViewInv);
    guMtxTranspose(modelViewInv, modelView);
    GX_LoadNrmMtxImm(modelView, GX_PNMTX0);
    LoadEnvTexMtx(modelView);

    SetupLightMask(material->GetShadingModel(), textMeshComp->GetLightingChannels(), false);
    SetupLightingChannels();

    GX_Begin(GX_TRIANGLES, GX_VTXFMT0, numVertices);

    const Vertex* vert = nullptr;

    for (uint32_t i = 0; i < numVertices; i++)
    {
        vert = &vertices[i];
        GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
        GX_Normal3f32(vert->mNormal.x, vert->mNormal.y, vert->mNormal.z);
        GX_TexCoord2f32(vert->mTexcoord0.x, vert->mTexcoord0.y);
        GX_TexCoord2f32(vert->mTexcoord1.x, vert->mTexcoord1.y);
    }

    GX_End();

    if (material->GetVertexColorMode() == VertexColorMode::TextureBlend)
    {
        // Reset swap tables used for texture blending.
        GX_SetTevSwapMode(0, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GX_SetTevSwapMode(1, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GX_SetTevSwapMode(2, GX_TEV_SWAP0, GX_TEV_SWAP0);
    }
}
#endif

// ParticleComp
#if OCT_PARTICLES
void GFX_CreateParticleCompResource(Particle3D* particleComp)
{

}

void GFX_DestroyParticleCompResource(Particle3D* particleComp)
{

}

void GFX_UpdateParticleCompVertexBuffer(Particle3D* particleComp, const std::vector<VertexParticle>& vertices)
{

}

void GFX_DrawParticleComp(Particle3D* particleComp)
{
    if (particleComp->GetNumParticles() > 0)
    {
        const std::vector<VertexParticle>& vertices = particleComp->GetVertices();
        uint32_t numVertices = (uint32_t)vertices.size();

        GX_ClearVtxDesc();
        GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
        GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
        GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);

        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);

        // TODO: Are both of these cache functions necessary to call?
        DCFlushRange((void*)vertices.data(), numVertices * sizeof(VertexParticle));
        GX_InvVtxCache();

        MaterialLite* material = Material::AsLite(particleComp->GetMaterial());

        if (material == nullptr)
        {
            material = Renderer::Get()->GetDefaultMaterial();
            OCT_ASSERT(material != nullptr);
        }

        BindMaterial(material, true, false, false);     // (particle vertices have no normals)

        Mtx model;
        Mtx view;
        Mtx modelView;

        glm::mat4 modelSrc = particleComp->GetUseLocalSpace() ? glm::transpose(particleComp->GetTransform()) : glm::mat4(1);
        glm::mat4 viewSrc = glm::transpose(gGxContext.mWorld->GetActiveCamera()->GetViewMatrix());

        memcpy(model, &modelSrc, sizeof(float) * 4 * 3);
        memcpy(view, &viewSrc, sizeof(float) * 4 * 3);
        c_guMtxConcat(view, model, modelView);

        GX_LoadPosMtxImm(modelView, GX_PNMTX0);

        uint32_t numParticles = particleComp->GetNumParticles();
        OCT_ASSERT(numParticles * 4 == numVertices);

        SetupLightMask(material->GetShadingModel(), particleComp->GetLightingChannels(), false);
        SetupLightingChannels();

        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, numParticles * 6);

        const VertexParticle* vert = nullptr;

        for (uint32_t i = 0; i < numParticles * 4; i += 4)
        {
            // A particle should have a constant color across all vertices.
            uint8_t* color = (uint8_t*)&(vertices[i + 0].mColor);

            vert = &vertices[i + 0];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);

            vert = &vertices[i + 1];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);

            vert = &vertices[i + 2];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);

            vert = &vertices[i + 2];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);

            vert = &vertices[i + 1];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);

            vert = &vertices[i + 3];
            GX_Position3f32(vert->mPosition.x, vert->mPosition.y, vert->mPosition.z);
            GX_Color4u8(color[3], color[2], color[1], color[0]);
            GX_TexCoord2f32(vert->mTexcoord.x, vert->mTexcoord.y);
        }

        GX_End();
    }
}
#endif

// Quad
void GFX_CreateQuadResource(Quad* quad)
{

}

void GFX_DestroyQuadResource(Quad* quad)
{

}

void GFX_UpdateQuadResourceVertexData(Quad* quad)
{

}

// TEV setup for YUV textures (video): converts full-range (JPEG) YCbCr to RGB on
// the GPU, then applies vertex color and the widget's uniform color.
//   R = Y + 1.402 (Cr - 0.5)
//   G = Y - 0.344 (Cb - 0.5) - 0.714 (Cr - 0.5)
//   B = Y + 1.772 (Cb - 0.5)
// Computed at half scale so every coefficient fits an 8-bit konst color, then
// doubled. Intermediate stages don't clamp, so negative values carry through.
static void SetupYuvTevStages(Texture* texture, GXColor uniformColor)
{
    TextureResource* resource = texture->GetResource();
    GX_LoadTexObj(&resource->mGxTexObj, GX_TEXMAP0);     // Y
    GX_LoadTexObj(&resource->mGxTexObjCb, GX_TEXMAP1);   // Cb
    GX_LoadTexObj(&resource->mGxTexObjCr, GX_TEXMAP2);   // Cr

    // Normalized texture coordinates are scaled per texcoord by the size of the texture
    // they're paired with, so the half-size chroma planes need their own texcoord
    // (sharing TEXCOORD0 with the luma plane samples one of them at the wrong scale).
    GX_SetNumTexGens(2);
    GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);

    GX_SetNumTevStages(8);

    GX_SetTevColorS10(GX_TEVREG0, { -90, 68, -113, 0 }); // Offsets / 2
    GX_SetTevColor(GX_TEVREG1, uniformColor);
    GX_SetTevKColor(GX_KCOLOR0, { 179, 0, 0, 0 });       // Cr -> R  (1.402 / 2)
    GX_SetTevKColor(GX_KCOLOR1, { 0, 91, 0, 0 });        // Cr -> G  (0.714 / 2)
    GX_SetTevKColor(GX_KCOLOR2, { 0, 0, 226, 0 });       // Cb -> B  (1.772 / 2)
    GX_SetTevKColor(GX_KCOLOR3, { 0, 44, 0, 0 });        // Cb -> G  (0.344 / 2)

    // Stage 0: Y / 2 + offsets
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_HALF, GX_CC_C0);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
    GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stages 1-4: add / subtract each chroma channel times its per-channel coefficients
    const uint8_t chromaStages[4] = { GX_TEVSTAGE1, GX_TEVSTAGE2, GX_TEVSTAGE3, GX_TEVSTAGE4 };
    const uint32_t chromaMaps[4] = { GX_TEXMAP2, GX_TEXMAP2, GX_TEXMAP1, GX_TEXMAP1 };
    const uint8_t chromaKonst[4] = { GX_TEV_KCSEL_K0, GX_TEV_KCSEL_K1, GX_TEV_KCSEL_K2, GX_TEV_KCSEL_K3 };
    const uint8_t chromaOps[4] = { GX_TEV_ADD, GX_TEV_SUB, GX_TEV_ADD, GX_TEV_SUB };

    for (uint32_t i = 0; i < 4; ++i)
    {
        const uint8_t stage = chromaStages[i];
        GX_SetTevOrder(stage, GX_TEXCOORD1, chromaMaps[i], GX_COLORNULL);
        GX_SetTevKColorSel(stage, chromaKonst[i]);
        GX_SetTevColorIn(stage, GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_CPREV);
        GX_SetTevColorOp(stage, chromaOps[i], GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }

    // Stage 5: double back to full scale and clamp
    GX_SetTevOrder(GX_TEVSTAGE5, GX_TEXCOORDNULL, GX_TEXMAP_DISABLE, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE5, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE5, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE5, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE5, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 6: modulate by vertex color
    GX_SetTevOrder(GX_TEVSTAGE6, GX_TEXCOORDNULL, GX_TEXMAP_DISABLE, GX_COLOR0A0);
    GX_SetTevColorIn(GX_TEVSTAGE6, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE6, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE6, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    GX_SetTevAlphaOp(GX_TEVSTAGE6, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 7: modulate by the widget's uniform color
    GX_SetTevOrder(GX_TEVSTAGE7, GX_TEXCOORDNULL, GX_TEXMAP_DISABLE, GX_COLOR0A0);
    GX_SetTevColorIn(GX_TEVSTAGE7, GX_CC_ZERO, GX_CC_C1, GX_CC_CPREV, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE7, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE7, GX_CA_ZERO, GX_CA_A1, GX_CA_APREV, GX_CA_ZERO);
    GX_SetTevAlphaOp(GX_TEVSTAGE7, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}

void GFX_DrawQuad(Quad* quad)
{
    // Setup render state / TEVs
    Renderer* renderer = Renderer::Get();
    Texture* texture = quad->GetTexture() ? quad->GetTexture() : renderer->mWhiteTexture.Get<Texture>();
    if (texture->IsEvicted())
    {
        return;                         // (its texels in ARAM, not main memory: nothing to draw from -- Texture::Evict)
    }

    glm::vec4 uniColor = glm::clamp(quad->GetColor(), 0.0f, 1.0f);
    GXColor uniColorGx = { uint8_t(uniColor.r * 255.0f),
                           uint8_t(uniColor.g * 255.0f),
                           uint8_t(uniColor.b * 255.0f),
                           uint8_t(uniColor.a * 255.0f) };

    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);

    if (texture->IsYuv())
    {
        SetupYuvTevStages(texture, uniColorGx);
    }
    else
    {
        GX_SetNumTevStages(2);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_LoadTexObj(&texture->GetResource()->mGxTexObj, GX_TEXMAP0);

        // TEV1 applies uniform color modulation
        GX_SetTevColor(GX_TEVREG0, uniColorGx);

        GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_C0, GX_CC_CPREV, GX_CC_ZERO);
        GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_A0, GX_CA_APREV, GX_CA_ZERO);
        GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_DISABLE, GX_COLOR0A0);
    }

    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);

    // Draw verts
    //DCFlushRange(mVertices, 4 * sizeof(VertexUI));
    //GX_InvVtxCache();

    Mtx modelViewUI;
    guMtxIdentity(modelViewUI);
    ApplyWidgetRotation(modelViewUI, quad);
    GX_LoadPosMtxImm(modelViewUI, GX_PNMTX0);

    VertexUI* vertices = quad->GetVertices();

    gGxContext.mLighting.mEnabled = false;
    gGxContext.mLighting.mMaterialSrc = GX_SRC_VTX;
    SetupLightingChannels();

    GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);

    for (uint32_t i = 0; i < 4; ++i)
    {
        GX_Position2f32(vertices[i].mPosition.x,
            vertices[i].mPosition.y);

        // Color needs to come before texcoord for some reason.
        uint8_t* color = (uint8_t*)&(vertices[i].mColor);
        GX_Color4u8(color[3], color[2], color[1], color[0]);

        GX_TexCoord2f32(vertices[i].mTexcoord.x,
            vertices[i].mTexcoord.y);
    }

    GX_End();
}

// Text
void GFX_CreateTextResource(Text* text)
{

}

void GFX_DestroyTextResource(Text* text)
{

}

void GFX_UpdateTextResourceUniformData(Text* text)
{

}

void GFX_UpdateTextResourceVertexData(Text* text)
{

}

void GFX_DrawText(Text* text)
{
    Renderer* renderer = Renderer::Get();

    Rect rect = text->GetRect();
    Font* font = text->GetFont();
    uint32_t numVisibleChars = text->GetNumVisibleCharacters();
    glm::vec2 justOff = text->GetJustifiedOffset();

    Mtx modelViewUI;
    guMtxIdentity(modelViewUI);
    glm::vec2 translation = glm::vec2(rect.mX + justOff.x, rect.mY + justOff.y);
    int32_t fontSize = font ? font->GetSize() : 32;
    float textScale = text->GetScaledTextSize() / fontSize;
    guMtxScale(modelViewUI, textScale, textScale, 1.0);
    guMtxTransApply(modelViewUI, modelViewUI, translation.x, translation.y, 0.0f);
    ApplyWidgetRotation(modelViewUI, text);
    GX_LoadPosMtxImm(modelViewUI, GX_PNMTX0);

    // Setup render state / TEVs
    Texture* texture = renderer->mWhiteTexture.Get<Texture>();

    if (font != nullptr &&
        font->GetTexture() != nullptr)
    {
        texture = font->GetTexture();
    }

    GX_SetNumTevStages(2);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);

    glm::vec4 uniColor = glm::clamp(text->GetColor(), 0.0f, 1.0f);
    GX_SetTevColor(GX_TEVREG0, { uint8_t(uniColor.r * 255.0f),
                                 uint8_t(uniColor.g * 255.0f),
                                 uint8_t(uniColor.b * 255.0f),
                                 uint8_t(uniColor.a * 255.0f) });

    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_C0, GX_CC_CPREV, GX_CC_ZERO);
    GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_A0, GX_CA_APREV, GX_CA_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_DISABLE, GX_COLOR0A0);

    // Font's used to be RGB, but they are now stored RGBA so we don't need to swizzle.
    // Keeping the code here as a reference in case swizzling comes in handy in the future.
    //GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP1);
    //GX_SetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_GREEN, GX_CH_BLUE, GX_CH_RED);

    GX_LoadTexObj(&texture->GetResource()->mGxTexObj, GX_TEXMAP0);

    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);

    // Draw verts
    //DCFlushRange(mVertices, 4 * sizeof(VertexUI));
    //GX_InvVtxCache();

    VertexUI* vertices = text->GetVertices();

    gGxContext.mLighting.mEnabled = false;
    gGxContext.mLighting.mMaterialSrc = GX_SRC_VTX;
    SetupLightingChannels();

    GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 6 * numVisibleChars);

    for (uint32_t i = 0; i < 6 * numVisibleChars; ++i)
    {
        GX_Position2f32(vertices[i].mPosition.x,
            vertices[i].mPosition.y);

        // Color needs to come before texcoord for some reason.
        uint8_t* color = (uint8_t*)&(vertices[i].mColor);
        GX_Color4u8(color[3], color[2], color[1], color[0]);

        GX_TexCoord2f32(vertices[i].mTexcoord.x,
            vertices[i].mTexcoord.y);
    }

    GX_End();

    //GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    //GX_SetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
}

// Poly
void GFX_CreatePolyResource(Poly* poly)
{

}

void GFX_DestroyPolyResource(Poly* poly)
{

}

void GFX_UpdatePolyResourceUniformData(Poly* poly)
{

}

void GFX_UpdatePolyResourceVertexData(Poly* poly)
{

}

void GFX_DrawPoly(Poly* poly)
{

}

void GFX_DrawStaticMesh(StaticMesh* mesh, Material* material, const glm::mat4& transform, glm::vec4 color)
{
    // TODO: For debug drawing
}

void GFX_RenderPostProcessPasses()
{
    
}

#endif
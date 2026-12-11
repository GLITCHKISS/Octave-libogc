#pragma once

#if API_GX

class Texture;
class StaticMesh;
class SkeletalMesh;
class StaticMesh3D;
class SkeletalMesh3D;
class Widget;

#include "Assets/MaterialLite.h"
#include "Graphics/GraphicsTypes.h"

#include <gccore.h>

// NEVER libogc's paired-single guMtxConcat (ps_guMtxConcat): it is BROKEN in the libogc this is
// built with (3.0.4). It loads the 0 of its constant { 0, 1 } (Unit01) with a psq_l addressed off
// r13 by an R_PPC_SDAREL16 relocation, and psq_l has only 12 bits of offset: the linker writes
// all 16, the top ones land in the instruction's W and I fields, and it loads ONE float (the 1
// comes free) from 608 bytes past r13 -- whatever variable the link happens to put there. Every
// matrix it makes then has that float times the first matrix's translation in its third column.
// In one game the address was inside StaticMesh::StageColorsFrom's read buffer: once a
// stage read colours into it, every 3D object was drawn with a garbage matrix --
// "stripes to a single point", the frame rate gone -- for as long as the game ran. It was zero
// until then, so all was well; another build's layout puts another variable there. The C concat
// is correct, and the engine calls it by name: c_guMtxConcat. The name guMtxConcat is pointed at
// it too, so a new call written the usual way cannot bring the broken one back. (No other libogc
// routine has such a load: the rest of gu_psasm reaches its constants with lfs, which has the 16
// bits. Check with: objdump -d -M gekko on the .elf and grep for a psq_l or psq_st off r13 or r2.)
#undef guMtxConcat
#define guMtxConcat c_guMtxConcat

void SetupLights();
void SetupLightMask(ShadingModel shadingModel,  uint8_t lightingChannels, bool useBakedLight);
void SetupLightingChannels();

void PrepareForwardRendering();
void PrepareUiRendering();

bool IsCpuSkinningRequired(SkeletalMesh3D* component);

// hasNormals: the draw's vertices carry normals. Without them a UV_MAP_ENVIRONMENT slot uses UV 0.
void BindMaterial(MaterialLite* material, bool useVertexColor, bool useBakedLighting, bool hasNormals = true);
// After BindMaterial, with the draw's normal matrix (as given to GX_LoadNrmMtxImm): loads the
// sphere-map matrix (GX_TEXMTX2) when the bound material has a UV_MAP_ENVIRONMENT slot.
void LoadEnvTexMtx(const Mtx normalMtx);
// The sphere-map matrix LoadEnvTexMtx loads for that normal matrix, made but not loaded (the GPU-skinned rigid
// vertices' own, each through its bone: Graphics_GX.cpp, DrawRigidBatches)
void GxEnvTexMtx(const Mtx normalMtx, Mtx env);
// The texture coordinates the last BindMaterial generates by the sphere map (bit n: GX_TEXCOORD0 + n; 0: none)
uint32_t GxBoundEnvTexCoords();
// Turns off indirect texturing (a TevMode::Warp material's) if any is on: GX_SetTevDirect on the
// stages that used it and GX_SetNumIndStages(0). Also puts back what only a material's GX program
// changes (MaterialLite, GxProgram.h): its channel controls, its stages' swap modes and swap table 0.
// BindMaterial, the UI pass and Octave's own TEV setups call it; code that sets up its own TEV stages
// during the 3D pass must call it too.
void GxResetIndirect();

// A refraction material's screen-space texgen matrix (GX_TEXMTX9) for a draw's world transform: see BindMaterial.
void GxLoadScreenTexMtx(const glm::mat4& world);
void BindStaticMesh(StaticMesh* staticMesh, uint32_t* instanceColors);
void BindSkeletalMesh(SkeletalMesh* skeletalMesh);

uint8_t ConfigTev(uint8_t tevStage, uint32_t textureSlot, TevMode mode, bool vertexColorBlend);

void ApplyWidgetRotation(Mtx& mtx, Widget* widget);

void* CreateMeshDisplayList(StaticMesh* staticMesh, bool useColor, uint32_t& outSize, bool compact = false);
// The static meshes' stripper (CreateMeshDisplayList), for other lists made of a mesh's faces (the skinned ones,
// Graphics_GX.cpp): at most kGxStripMaxFaces faces (three indices each) at a time. The same triangles, the same
// winding (a face with no area left out); its arrays are its scratch, good until the next call.
static const uint32_t kGxStripMaxFaces = 1024;
struct GxStrips
{
    uint32_t mNumStrips;
    const uint16_t* mStripLen;      // each strip's length in vertices
    uint32_t mNumStripVerts;
    const uint16_t* mStripVerts;    // the strips' vertices, one after another
    uint32_t mNumSingles;           // vertices in mSingles: the triangles no strip took, as a plain list
    const uint16_t* mSingles;
};
GxStrips GxStripFaces(const IndexType* faceIdx, uint32_t faces);
// GPU skinning of a CPU-skinned mesh's rigid vertices (Graphics_GX.cpp): true when the component's skinned array
// keeps its rigid vertices (one bone, weight 1) as the mesh has them, for the GPU to put through their bones, and
// only `blended` need skinning on the CPU (`rigid`: the others, to copy in from the mesh once an array).
bool GxSkinRigidPlan(SkeletalMesh3D* component, const uint16_t*& blended, uint32_t& numBlended,
                     const uint16_t*& rigid, uint32_t& numRigid);
// Out of the data cache, just these of a skinned array's vertices (`which` in order)
void GxFlushSkinnedVertices(const CpuSkinnedVertex* vertices, const uint16_t* which, uint32_t count);
void GFX_SetCompactUnlitMeshes(bool compact);
bool GFX_GetCompactUnlitMeshes();
void GFX_SetQuantizedMeshes(bool quantized);
bool GFX_GetQuantizedMeshes();
// On top of GFX_SetQuantizedMeshes: meshes with vertex colours, and with a second UV set of their
// own, quantized too (GxUtils.cpp). Off unless a game turns it on.
void GFX_SetQuantizedMeshesExtended(bool extended);
bool GFX_GetQuantizedMeshesExtended();
// Which meshes may be quantized as they load (nullptr: any that fit): a game whose code reads or
// rewrites some meshes' float vertices (GetVertices) answers false for those -- quantized, they have none.
typedef bool (*GxQuantizeFilter)(class StaticMesh* mesh);
void GFX_SetQuantizeFilter(GxQuantizeFilter filter);
bool GFX_QuantizeAllowed(class StaticMesh* mesh);
// Anisotropic filtering, texture by texture (GxUtils.cpp): a game answers 2 or 4 for the textures seen at a slant (a sea,
// a floor), 1 for the rest. Set it before the textures load. (nullptr, as ever: none.)
typedef uint8_t (*GxAnisotropyFilter)(class Texture* texture);
void GFX_SetTextureAnisotropy(GxAnisotropyFilter filter);
uint8_t GFX_TextureAnisotropy(class Texture* texture);
// Trilinear filtering, texture by texture (GxUtils.cpp): a mipmapped linear texture blends its two nearest mips
// (GX_LIN_MIP_LIN), which takes the GPU's texture unit twice the cycles of one (GX_LIN_MIP_NEAR). A game answers false
// for the textures that don't need it. Set it before the textures load. (nullptr, as ever: all trilinear.)
typedef bool (*GxTrilinearFilter)(class Texture* texture);
void GFX_SetTextureTrilinear(GxTrilinearFilter filter);
bool GFX_TextureTrilinear(class Texture* texture);
// A quantized vertex: int16 x, y, z; int8 normal x, y, z; a pad byte; int16 s, t (GxUtils.cpp)
static const uint32_t kQuantStride = 14;
bool GFX_MaterialAllowsCompact(class Material* material);
void CallMeshDisplayList(void* displayList, uint32_t size);
void DestroyMeshDisplayList(void* displayList);
// A mesh's batches one at a time: how many (0 without lists), each one's bounding sphere in the mesh's own space (a
// radius of 1e30 never to be left out), and each drawn on its own. A map-sized mesh's batches are patches of ground
// (CreateMeshDisplayList): the projected shadows' receivers draw the ones under a shadow.
uint32_t GxMeshListCount(void* displayList, uint32_t size);
void GxMeshListSphere(void* displayList, uint32_t i, float center[3], float& radius);
void GxCallMeshListPart(void* displayList, uint32_t i);
// Whether a batch may be on screen, its sphere through `modelView` against the camera's view (GxSetCullFrustum): true
// whenever culling is off.
bool GxMeshListPartInView(void* displayList, uint32_t i, const Mtx modelView);

// BATCH CULLING: a mesh's display lists are batches with bounding spheres; this draws only the
// batches in view. GFX_BeginView sets the frustum from the camera's projection (GxSetCullFrustum),
// GFX_DrawStaticMeshComp and the projected shadows' receivers call it. A batch wholly off screen
// would have been clipped whole by the GPU after transforming it: the picture is the same. A mesh
// whose vertices move has GxMeshListsNoCull (its batches never left out). A map-sized mesh's
// batches are patches of ground (CreateMeshDisplayList), so the ground out of view is left out.
void CallMeshDisplayListCulled(void* displayList, uint32_t size, const Mtx modelView);
void GxSetCullFrustum(bool enabled, float tanHalfX, float tanHalfY, float nearZ, float farZ);
// For a mesh whose vertices move after its lists are built: its batches are never left out.
void GxMeshListsNoCull(void* displayList);

// The GPU may still be drawing the last frame while the CPU works on the next (Graphics_GX.cpp).
// GxWaitGpu: wait until it has drawn everything queued so far -- before rewriting in place any
// memory it reads. GxDeferFree: free a block it may still be reading once it is done with it.
void GxWaitGpu();
void GxDeferFree(void* block);

// The GPU's big blocks (textures' texels, meshes' display lists: 32-byte aligned) from their own region at the top of
// the arena, the heap below growing up to it: the small blocks a scene leaves behind (in the heap) never cut up the
// space its textures and lists had, and the next scene's find it whole (GxGpuMem.cpp). Null when the region has no
// room (or for a block under 4 KB): then from the heap as before. GxGpuFree takes either (and GxDeferFree's blocks go
// there): false if it wasn't the region's.
void* GxGpuAlloc(uint32_t size);
bool GxGpuFree(void* block);
// A block wanted for a while and then let go (a menu's art back from ARAM): a hole already in the region first, then
// the heap's holes, and only then the region grown -- leaving the heap a little to grow into (GxGpuMem.cpp)
void* GxGpuAllocTransient(uint32_t size);
size_t GxGpuFreeBytes();         // its free blocks (free memory all the same)
const char* GxMemoryReport();     // where the memory is, for a log line (GxGpuMem.cpp)
void GxGpuRegionEnable(bool enable);   // on unless a game turns it off: then all from the heap
// The region's book checked: null if sound, else what's wrong (outAddr: where; outIndex: which block). OctHeapCheck.
const char* GxGpuCheck(uint32_t* outAddr, uint32_t* outIndex);
void GxCountDraw(uint32_t verts, uint32_t tris);

// BindMaterial skips loading GX_TEXMTX0/1 when they already hold its UV offset and scale: code that loads either
// itself calls this after (the engine clears it each frame too).
void GxInvalidateTexMtxCache();

#endif
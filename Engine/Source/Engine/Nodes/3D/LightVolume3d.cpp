#include "Nodes/3D/LightVolume3d.h"
#include "Graphics/Graphics.h"

FORCE_LINK_DEF(LightVolume3D);
DEFINE_NODE(LightVolume3D, StaticMesh3D);

LightVolume3D::LightVolume3D()
{
    mName = "Light Volume";
    mBakeLighting = false;
}

LightVolume3D::~LightVolume3D()
{
}

const char* LightVolume3D::GetTypeName() const
{
    return "LightVolume";
}

void LightVolume3D::GatherProperties(std::vector<Property>& outProps)
{
    StaticMesh3D::GatherProperties(outProps);
    SCOPED_CATEGORY("Light Volume");
    outProps.push_back(Property(DatumType::Color, "Color", this, &mColor));
}

void LightVolume3D::Render()
{
    GFX_DrawLightVolumeComp(this);
}

void LightVolume3D::GatherProxyDraws(std::vector<DebugDraw>& inoutDraws)
{
    StaticMesh3D::GatherProxyDraws(inoutDraws);

    DebugDraw debugDraw;
    debugDraw.mMesh = mStaticMesh.Get<StaticMesh>();
    debugDraw.mTransform = mTransform;
    debugDraw.mColor = glm::vec4(1.0f, 0.6f, 0.1f, 1.0f);
    debugDraw.mNode = this;
    inoutDraws.push_back(debugDraw);
}

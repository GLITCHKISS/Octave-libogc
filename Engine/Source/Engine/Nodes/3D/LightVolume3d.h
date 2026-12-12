#pragma once

#include "Nodes/3D/StaticMesh3d.h"

// A light volume: a closed mesh around a light. Only opaque or masked static scene meshes
// explicitly marked with SceneReceiverTag receive its additive colour (RGB times alpha). Hard
// edged, no falloff: the mesh's facets cut through the surfaces as its outline. Nested volumes (several sizes round
// one light) add up into steps. Drawn after everything solid and before anything see-through, with the frame's
// destination alpha as its scratch, as the shadow volumes are (ShadowMesh3D): no list of surfaces, so it lights
// walls and floors before any actors are drawn. GameCube (GX) only; the
// editor's Vulkan view doesn't draw it.
class LightVolume3D : public StaticMesh3D
{
public:

    DECLARE_NODE(LightVolume3D, StaticMesh3D);

    // Opt in on the map mesh itself. Children and attached props do not inherit this tag.
    static constexpr const char* SceneReceiverTag = "LightVolumeScene";

    LightVolume3D();
    ~LightVolume3D();

    virtual const char* GetTypeName() const override;
    virtual void GatherProperties(std::vector<Property>& outProps) override;

    virtual void Render() override;

    virtual void GatherProxyDraws(std::vector<DebugDraw>& inoutDraws) override;

    // rgb: the light's colour; a: its strength (how much of it is added: 0..1, kept to 6 bits on the GameCube)
    void SetColor(const glm::vec4& color) { mColor = color; }
    const glm::vec4& GetColor() const { return mColor; }

protected:

    glm::vec4 mColor = glm::vec4(1.0f, 0.56f, 0.14f, 0.14f);
};

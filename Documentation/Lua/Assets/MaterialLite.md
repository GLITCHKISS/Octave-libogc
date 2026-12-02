# MaterialLite

A material that is supported on all platforms.

Inheritance:
* [Asset](Asset.md)
* [Material](Material.md)

---
### MaterialLite.Create(srcMat)
Create a new MaterialLite instance. A source MaterialLite can be passed in to initialize the new material's parameters.

Sig: `matLite = MaterialLite.Create(srcMat=nil)`
 - Arg: `MaterialLite srcMat` Optional source material
 - Ret: `MaterialLite matLite` Newly created material
---
### SetTexture
Set the texture at a given slot. MaterialLite supports up to 4 textures, slots 1 to 4.

Only the slots in use are drawn (see [GetNumTextures](#getnumtextures)): a slot past them is drawn with the white texture, whatever was set there. A texture set in a slot past the ones in use raises the count to take it in, so a material made with `MaterialLite.Create()`, which uses one, can have a second texture set on it and draw it.

Sig: `MaterialLite:SetTexture(slot, texture)`
 - Arg: `integer slot` Texture slot (1 to 4)
 - Arg: `Texture texture` Texture asset
---
### GetTexture
Get the texture assigned to a given slot. MaterialLite supports up to 4 textures, slots 1 to 4. A slot past the ones in use gives the white texture it's drawn with.

Sig: `texture = MaterialLite:GetTexture(slot)`
 - Arg: `integer slot` Texture slot (1 to 4)
 - Ret: `Texture texture` Assigned texture asset
---
### GetNumTextures
Get how many texture slots are in use, from slot 1. A new material uses 1; a material asset uses what was saved with it (its Num Textures in the editor).

Sig: `count = MaterialLite:GetNumTextures()`
 - Ret: `integer count` Slots in use (0 to 4)
---
### SetNumTextures
Set how many texture slots are in use, from slot 1. Slots past them are drawn with the white texture. `SetTexture` raises the count itself, so this is needed only to lower it, or to use slots whose textures a source material already has.

Sig: `MaterialLite:SetNumTextures(count)`
 - Arg: `integer count` Slots in use (0 to 4)
---
### GetShadingModel
Get the shading model.

See [ShadingModel](../Misc/Enums.md#shadingmodel)

Sig: `shadingModel = MaterialLite:GetShadingModel()`
 - Ret: `ShadingModel(integer) shadingModel` Material shading model
---
### SetShadingModel
Set the shading model.

See [ShadingModel](../Misc/Enums.md#shadingmodel)

Sig: `MaterialLite:SetShadingModel(shadingModel)`
 - Arg: `ShadingModel(integer) shadingModel` Material shading model
---
### SetBlendMode
Set the blend mode.

See [BlendMode](../Misc/Enums.md#blendmode)

Sig: `MaterialLite:SetBlendMode(blendMode)`
 - Arg: `BlendMode(integer) blendMode` Material blend mode
---
### GetUvOffset
Get the UV offset for a given UV channel.

Sig: `offset = MaterialLite:GetUvOffset(index=1)`
 - Arg: `integer index` UV index (either 1 or 2)
 - Ret: `Vector offset` UV offset
---
### SetUvOffset
Set the UV offset for a given UV channel.

Sig: `MaterialLite:SetUvOffset(offset, index=1)`
 - Arg: `Vector offset` UV offset
 - Arg: `integer index` UV index (either 1 or 2)
---
### GetUvScale
Get the UV scale for a given UV channel.

Sig: `scale = MaterialLite:GetUvScale(index=1)`
 - Arg: `integer index` UV index (either 1 or 2)
 - Ret: `Vector scale` UV scale
---
### SetUvScale
Set the UV scale for a given UV channel.

Sig: `MaterialLite:SetUvScale(scale, index=1)`
 - Arg: `Vector scale` UV scale
 - Arg: `integer index` UV index (either 1 or 2)
---
### GetColor
Get the material color.

Sig: `color = MaterialLite:GetColor()`
 - Ret: `Vector color` Material color
---
### SetColor
Set the material color.

Sig: `MaterialLite:SetColor(color)`
 - Arg: `Vector color` Material color
---
### EnableFresnel
Enable fresnel shading.

Sig: `MaterialLite:EnableFresnel(enable)`
 - Arg: `bool enable` Enable fresnel
---
### IsFresnelEnabled
Check whether fresnel is enabled.

Sig: `enabled = MaterialLite:IsFresnelEnabled()`
 - Ret: `bool enabled` If fresnel is enabled
---
### HasGxProgram
Check whether the material carries a raw GX program: a block of GX state that is the whole material on the GameCube (other platforms draw it by its own settings). See [GxProgram](../../Info/GxProgram.md).

Sig: `hasProgram = MaterialLite:HasGxProgram()`
 - Ret: `bool hasProgram` If it has a GX program
---
### GetFresnelColor
Get the fresnel color.

Sig: `color = MaterialLite:GetFresnelColor()`
 - Ret: `Vector color` Fresnel color
---
### SetFresnelColor
Set the fresnel color.

Sig: `MaterialLite:SetFresnelColor(color)`
 - Arg: `Vector color` Fresnel color
---
### GetFresnelPower
Get the fresnel power.

Sig: `power = MaterialLite:GetFresnelPower()`
 - Ret: `number power` Fresnel power
---
### SetFresnelPower
Set the fresnel power.

Sig: `MaterialLite:SetFresnelPower(power)`
 - Arg: `number power` Fresnel power
---
### GetEmission
Get the emission intensity. This is only used by the experimental light baking and path tracing mode.

Sig: `emission = MaterialLite:GetEmission()`
 - Ret: `number emission` Emission intensity
---
### SetEmission
Set the emission intensity. This is only used by the experimental light baking and path tracing mode.

On a material with a `TevMode.Warp` slot, this value is instead the warp strength (see [TevMode](../Misc/Enums.md#tevmode)), and the material does not emit light in the bake.

Sig: `MaterialLite:SetEmission(emission)`
 - Arg: `number emission` Emission intensity
---
### IsRefract
Check whether the material is a refraction material (see SetRefract).

Sig: `refract = MaterialLite:IsRefract()`
 - Ret: `boolean refract` Is a refraction material
---
### SetRefract
Make the material show what is behind it (GameCube and Vulkan). Its texture slot 0 is replaced by a copy of the frame taken before the translucent draws, sampled at each pixel's own place on the screen, and warped by the material's `TevMode.Warp` slot if it has one (its strength is the emission value). Use a translucent blend mode so it draws after the copy, with a sort priority below the materials drawn over it. Not saved with the asset: set it at runtime. The 3DS does not draw the material.

The copy is taken only on frames where a refraction material is drawn, at half the screen's size. On GameCube it is RGB565 (about 169 KB, made the first time); on Vulkan the forward pass is ended, the scene colour blitted to a half-size image, and the pass resumed.

Sig: `MaterialLite:SetRefract(refract)`
 - Arg: `boolean refract` Make it a refraction material
---
### GetWrapLighting
Get the wrap lighting intensity. This is only supported on Vulkan platforms.

Sig: `wrap = MaterialLite:GetWrapLighting()`
 - Ret: `number wrap` Wrap lighting intensity
---
### SetWrapLighting
Set the wrap lighting intensity. This is only supported on Vulkan platforms.

Sig: `MaterialLite:SetWrapLighting(wrap)`
 - Arg: `number wrap` Wrap lighting intensity
---
### GetSpecular
Get the specular intensity.

Sig: `specular = MaterialLite:GetSpecular()`
 - Ret: `number specular` Specular intensity
---
### SetSpecular
Set the specular intensity.

Sig: `MaterialLite:SetSpecular(specular)`
 - Arg: `number specular` Specular intensity
---
### GetOpacity
Get the opacity (used by Translucent and Additive materials).

Sig: `opacity = MaterialLite:GetOpacity()`
 - Ret: `number opacity` Material opacity (0 - 1)
---
### SetOpacity
Set the opacity (used by Translucent and Additive materials).

Sig: `MaterialLite:SetOpacity(opacity)`
 - Arg: `number opacity` Material opacity (0 - 1)
---
### SetMaskCutoff
Set the mask cutoff (used by Masked materials).

Sig: `MaterialLite:SetMaskCutoff(cutoff)`
 - Arg: `number cutoff` Mask cutoff (0 - 1)
---
### SetSortPriority
Set the sort priority. This is used mainly by translucent rendering. Objects will be sorted by distance from the camera if their priorities are the same.

Sig: `MaterialLite:SetSortPriority(priority)`
 - Arg: `integer priority` Sort priority
---
### SetDepthTestDisabled
Set whether depth testing is disabled for this material. TODO: This should probably be changed to "SetDepthTestingEnabled()".

Sig: `MaterialLite:SetDepthTestDisabled(disabled)`
 - Arg: `boolean disabled` True to DISABLE depth testing
---
### GetUvMap
Get the assigned UV map for a given texture slot.

Unlike `SetTexture`, the slot counts from 0: slot 0 is `SetTexture`'s slot 1.

Sig: `uvMap = MaterialLite:GetUvMap(slot)`
 - Arg: `integer slot` Texture slot (0 to 3)
 - Ret: `integer uvMap` Assigned UV map, counted from 1: 1 the first UV set, 2 the second, 3 the environment map (one more than `SetUvMap` takes)
---
### SetUvMap
Set the assigned UV map for a given texture slot.

Unlike `SetTexture`, the slot counts from 0: slot 0 is `SetTexture`'s slot 1.

Sig: `MaterialLite:SetUvMap(slot, uvMap)`
 - Arg: `integer slot` Texture slot (0 to 3)
 - Arg: `integer uvMap` UV map, counted from 0: 0 the first UV set, 1 the second, 2 the environment map
---
### GetTevMode
Get the assigned TEV mode for a given texture slot. The TEV controls how multiple textures are combined together.

See [TevMode](../Misc/Enums.md#tevmode)

Unlike `SetTexture`, the slot counts from 0: slot 0 is `SetTexture`'s slot 1.

Sig: `tevMode = MaterialLite:GetTevMode(slot)`
 - Arg: `integer slot` Texture slot (0 to 3)
 - Ret: `TevMode(integer) tevMode` TEV mode
---
### SetTevMode
Set the assigned TEV mode for a given texture slot. The TEV controls how multiple textures are combined together.

See [TevMode](../Misc/Enums.md#tevmode)

Unlike `SetTexture`, the slot counts from 0: slot 0 is `SetTexture`'s slot 1.

Sig: `MaterialLite:SetTevMode(slot, tevMode)`
 - Arg: `integer slot` Texture slot (0 to 3)
 - Arg: `TevMode(integer) tevMode` TEV mode
---
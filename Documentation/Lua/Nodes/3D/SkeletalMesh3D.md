# SkeletalMesh3D

A node that renders a skeletal mesh. Multiple animations can be played at the same time.

Inheritance:
* [Node](../Node.md)
* [Node3D](Node3D.md)
* [Primitive3D](Primitive3D.md)
* [Mesh3D](Mesh3D.md)

---

### SetSkeletalMesh
Set the skeletal mesh asset.

Sig: `SkeletalMesh3D:SetSkeletalMesh(mesh)`
 - Arg: `SkeletalMesh mesh` The skeletal mesh asset
---
### GetSkeletalMesh
Get the skeletal mesh asset.

Sig: `mesh = SkeletalMesh3D:GetSkeletalMesh()`
 - Ret: `SkeletalMesh mesh` The skeletal mesh asset
---
### PlayAnimation
Play an animation contained within the skeletal mesh asset. Multiple animations can be played at the same time by placing them into different slots. There are 8 available animation slots (0 through 7). Animations in higher slots will be processed after earlier slots. Blending between animations can be accomplished by adjusting the weight parameter.

Note: You can update an animation (for instance, change its speed) by calling PlayAnimation() a second time with the same animation name and updated options.

Sig: `SkeletalMesh3D:PlayAnimation(animName, slot=-1, loop=false, speed=1, weight=1)`
 - Arg: `string animName` Name of the animation to play
 - Arg: `integer slot` Animation slot (0 - 7, or -1 to place at next available slot)
 - Arg: `boolean loop` Should the animation loop once reaching the end
 - Arg: `number speed` Speed multiplier. 1 = normal speed.
 - Arg: `number weight` How much weight should be given to the animation. (1 = default)

Old signature kept for backwards compatibility:

Sig: `SkeletalMesh3D:PlayAnimation(animName, loop=false, speed=1, weight=1, slot=-1)`

---
### StopAnimation
Stop a specific animation.

Sig: `SkeletalMesh3D:StopAnimation(animName, cancelQueued=false)`
 - Arg: `string animName` Name of the animation to cancel
 - Arg: `boolean cancelQueued` Whether to remove the animation from play queue if it hasn't been played yet.
---
### StopAllAnimations
Stop all animations.

Sig: `SkeletalMesh3D:StopAllAnimations(cancelQueued=false)`
 - Arg: `boolean cancelQueued` Whether to remove all queued animations as well.
---
### IsAnimationPlaying
Check if an animation is playing.

Sig: `playing = SkeletalMesh3D:IsAnimationPlaying(animName)`
 - Arg: `string animName` Name of animation
 - Ret: `boolean playing` Is animation playing
---
### QueueAnimation
Queue an animation to be played. A target animation name can be provided to wait on, otherwise the queued animation will be played after the animation in the highest slot finishes.

Sig: `SkeletalMesh3D:QueueAnimation(animName, dependentAnimName=nil, slot=-1, loop=false, speed=1, weight=1)`
 - Arg: `string animName` Name of animation to queue
 - Arg: `string dependentAnimName` Name of dependent anim to wait on
 - Arg: `integer slot` Animation slot (0 - 7, or -1 to place at next available slot)
 - Arg: `boolean loop` Whether to loop
 - Arg: `number speed` Speed multiplier
 - Arg: `number weight` Animation blending weight (0 - 1)

 Old signature kept for backwards compatibility:

 Sig: `SkeletalMesh3D:QueueAnimation(animName, loop, dependentAnimName=nil, speed=1, weight=1, slot=-1)`

---
### CancelQueuedAnimation
Cancel a queued animation by name.

Sig: `SkeletalMesh3D:CancelQueuedAnimation(animName)`
 - Arg: `string animName` Name of animation to cancel
---
### CancelAllQueuedAnimations
Cancel all queued animations.

Sig: `SkeletalMesh3D:CancelAllQueuedAnimations()`

---
### SetInheritPose
Whether this skeletal mesh node should inherit its pose from its parent node (assuming its parent node is also a SkeletalMesh3D node). This is useful for things like having clothing or accessories animate when the base body mesh moves on a character for instance.

Sig: `SkeletalMesh3D:SetInheritPose(inheritPose)`
 - Arg: `boolean inheritPose` Whether to inherit parent pose
---
### IsInheritPoseEnabled
Check if this node is set to inherit its parent's pose.

Sig: `inheritPose = SkeletalMesh3D:IsInheritPoseEnabled()`
 - Ret: `boolean inheritPose` Whether pose is inherited
---
### ResetAnimation
Reset all animations to their beginning frame.

Sig: `SkeletalMesh3D:ResetAnimation()`

---
### GetAnimationSpeed
Get this node's animation playback speed. This playback speed multiplier is applied to ALL animations uniformly.

Sig: `speed = SkeletalMesh3D:GetAnimationSpeed()`
 - Ret: `number speed` Animation playback speed
---
### SetAnimationSpeed
Set this node's animation playback speed. This playback speed multiplier is applied to ALL animations uniformly.

Sig: `SkeletalMesh3D:SetAnimationSpeed(speed)`
 - Arg: `number speed` Animation playback speed
---
### SetAnimationPaused
Use to pause and unpause this node from animating.

Sig: `SkeletalMesh3D:SetAnimationPaused(paused)`
 - Arg: `boolean paused` Whether to pause
---
### IsAnimationPaused
Check if this node's animation is paused. (for all animations).

Sig: `paused = SkeletalMesh3D:IsAnimationPaused()`
 - Ret: `boolean paused` Whether node animation is paused
---
### GetBonePosition
Get a bone's world space position.

Sig: `position = SkeletalMesh3D:GetBonePosition(boneName)`
 - Arg: `string boneName` Bone name to query
 - Ret: `Vector position` Bone world space position
---
### GetBoneRotation
Get a bone's (local?) rotation as euler angles. I don't think this works yet.
TODO: Fix GetBoneRotation().

Sig: `rotEuler = SkeletalMesh3D:GetBoneRotation(boneName)`
 - Arg: `string boneName` Bone name to query
 - Ret: `Vector rotEuler` Bone rotation as euler angles
---
### GetBoneScale
Get a bone's scale (in local space?). I don't think this works yet.
TODO: Fix GetBoneScale().

Sig: `scale = SkeletalMesh3D:GetBoneScale(boneName)`
 - Arg: `string boneName` Bone name to query
 - Ret: `Vector scale` Scale of bone
---
### SetBonePosition
Set a bone's world space position. Not yet implemented.
TODO: Implement SetBonePosition().

Sig: `SkeletalMesh3D:SetBonePosition(boneName, position)`
 - Arg: `string boneName` Name of bone to adjust
 - Arg: `Vector position` World space position to place bone
---
### SetBoneRotation
Set a bone's local space rotation from euler angles. Not yet implemented.
TODO: Implement SetBoneRotation().

Sig: `SkeletalMesh3D:SetBoneRotation(boneName, rotEuler)`
 - Arg: `string boneName` Name of bone to adjust
 - Arg: `Vector rotEuler` Rotation in euler angles
---
### SetBoneScale
Set a bone's local space scale. Not yet implemented.
TODO: Implement SetBoneScale().

Sig: `SkeletalMesh3D:SetBoneScale(boneName, scale)`
 - Arg: `string boneName` Name of bone to adjust
 - Arg: `Vector scale` Bone scale
---
### SetBoneRotationOffset
Lay a turn over a bone's animated rotation, in its parent's space. The animations keep playing under it: a head turned toward something still nods with its idle. Held until cleared.

Sig: `SkeletalMesh3D:SetBoneRotationOffset(boneName, rotEuler)`
 - Arg: `string boneName` Name of bone to turn
 - Arg: `Vector rotEuler` The turn in euler angles (degrees), in the bone's parent's space
---
### ClearBoneRotationOffset
Take off a turn set with SetBoneRotationOffset.

Sig: `SkeletalMesh3D:ClearBoneRotationOffset(boneName)`
 - Arg: `string boneName` Name of bone
---
### GetNumBones
Get the number of bones this mesh node is using.

Sig: `numBones = SkeletalMesh3D:GetNumBones()`
 - Ret: `integer numBones` The number of bones in the mesh asset
---
### SetAnimEventHandler
Set an animation event handler. An animation event can be setup by creating a bone with the name "Event_MyAnimEvent". When any animation event is triggered on this node, the given function will be called so that you can handle it.

Events will be triggered wherever there is a keyframe on the timeline (I don't think it matters if it's position, rotation, or scale). Make sure your asset is not using Sampled frames when exporting the animation.

Sig: `SkeletalMesh3D:SetAnimEventHandler(handlerFunc)`
 - Arg: `function handlerFunc` Anim event function handler that will be called when an anim event is triggered/played.
---
### SetBoundsRadiusOverride
Override the bounds radius. Because animations can cause vertices to extend past the default pose bounds, this function lets you override the radius to avoid erroneous frustum culling. Setting the bounds radius to 0 will use the mesh default radius.

Sig: `SkeletalMesh3D:SetBoundsRadiusOverride(radius)`
 - Arg: `number radius` Override radius
---
### GetBoundsRadiusOverride
Get the overridden bounds radius.

Sig: `radius = SkeletalMesh3D:GetBoundsRadiusOverride()`
 - Ret: `number radius` Override radius
---
### SetShadowRange
Set the world heights its projected shadow (`EnableCastShadows`) may fall between: only what lies between `low` and `high` takes it. Without a range, the shadow falls on what's no higher than the node's origin and a little (0.3 m: its feet, for a mesh made with its origin there), and on anything under that, so a character standing on a platform shadows the floor under the platform too. Set it every frame from the ground under the character (a little under it, for slopes and edges) to its feet and a little. Set at runtime: not saved. GameCube and Vulkan.

Sig: `SkeletalMesh3D:SetShadowRange(low, high)`
 - Arg: `number low` The lowest world height the shadow falls on
 - Arg: `number high` The highest
---
### ClearShadowRange
Go back to the shadow's own rule (see `SetShadowRange`).

Sig: `SkeletalMesh3D:ClearShadowRange()`
---
### GetShadowRange
Get the shadow range set with `SetShadowRange`, or nil if none is.

Sig: `low, high = SkeletalMesh3D:GetShadowRange()`
 - Ret: `number low` The lowest world height the shadow falls on (nil: no range)
 - Ret: `number high` The highest
---
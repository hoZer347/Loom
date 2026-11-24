#pragma once

#include "Loom API.h"

#include "Component.h"

#include "glm/glm.hpp"

#include <string>
#include <vector>


namespace Loom
{
	struct GameObject;
	struct Mesh;
	struct MeshBatch;

	/**
	* Loom::Light
	* - A directional light, and the shadow map it casts
	* - Scene::Render uses the first enabled one in the hierarchy, renders
	*   every enabled Mesh whose shader has shadows on, and every enabled
	*   shadow-casting Sprite, into its shadow map, then hands it to each one's
	*   program as the main pass draws. A shader with transparency on casts a
	*   shadow as dark as the alpha its fragment stage writes. In a scene
	*   without one, Light::ApplyNone stands in, and a lit shader shows its
	*   colour flat
	* - A shader with shading on has the engine light it (see ShaderSettings);
	*   one with it off can still light itself with the functions below.
	*   A fragment stage that calls LoomLight already lights itself, so shading
	*   leaves it be and it is lit once, as with shading off
	* - The shadow map covers a box of shadowExtent either side of shadowCenter,
	*   seen along Direction; geometry outside it is lit
	* - It shines along its GameObject's -Z, the way a Camera looks, so the
	*   Transform's rotation aims it
	* - A shader lights itself by calling into the GLSL the engine puts in
	*   front of a stage that uses it, when the shader is compiled:
	*     vertex:   vec4 LoomLightSpace(vec4 world)
	*                 where a world position lands in the shadow map; pass it on
	*     fragment: float LoomShadow(vec4 lightSpace)
	*                 how much light reaches the fragment, 0 to 1
	*               vec3 LoomLight(vec3 normal, vec4 lightSpace)
	*                 ambient plus the shadowed diffuse, to multiply a colour by.
	*                 It reads the shadow a little out along normal (a world
	*                 space normal, zeros for none), so it is the normal that
	*                 lights the fragment that keeps a surface from shadowing
	*                 itself, however the vertex stage got lightSpace
	*               vec3 LoomLight(vec3 normal)
	*                 the same, unshadowed
	* - That GLSL declares u_lightViewProjection, u_shadowTexel,
	*   u_lightDirection, u_lightColor, u_ambient, u_shadowMap and u_shadowsOff, so a stage that uses it must
	*   not declare them
	* - A Material with shadows off is left out of the shadow map, and
	*   LoomShadow answers fully lit for it
	*/
	struct LOOM_API Light : Component<Light, "Rendering">
	{
		#pragma region Shadow Map

		~Light();

		// The transform the shadow map is rendered with, from world space into
		// the light's clip space.
		glm::mat4 ViewProjection() const;

		// Renders every mesh under the roots whose shader has shadows on, and
		// whose material has not turned them off, into the shadow map. Leaves
		// the framebuffer and viewport the way it found them, so it can run
		// inside whatever target the scene is being drawn into.
		void RenderShadowMap(const std::vector<GameObject*>& roots);

		#pragma endregion

		#pragma region Lighting

		// Hands the light and its shadow map to the program a mesh is about to
		// draw with.
		void Apply(uint32_t program) const;

		// For a mesh drawn with no light in its scene. A lit shader still gets a
		// depth texture behind its sampler, with nothing in shadow, and shows its
		// colour flat at full ambient.
		static void ApplyNone(uint32_t program);

		// The GLSL to put in front of a stage's source: the library above when
		// the source calls into it, otherwise nothing, so a shader that never
		// lights itself carries no shadow sampler. A fragment stage that calls
		// LoomLight or LoomShadow gets the light space uniforms too, and may call
		// LoomLightSpace.
		static std::string VertexLibrary(const std::string& source);
		static std::string FragmentLibrary(const std::string& source);

		// Whether the stage calls LoomLight, so it lights itself.
		static bool CallsLight(const std::string& source);

		// The light the scene being rendered is lit by, for as long as
		// Scene::Render is drawing it.
		static inline Light* current = nullptr;

		#pragma endregion

		#pragma region Light

		// A sun's slant, for a new Light that nothing has aimed yet.
		static constexpr glm::vec3 DefaultDirection = glm::vec3(-0.4f, -1.0f, -0.3f);

		// The rotation that shines a Light along direction.
		static glm::vec3 RotationAlong(const glm::vec3& direction);

		// The way the light shines, in world space.
		glm::vec3 Direction() const;

		void OnFieldRead(const SerializedField& field) override;
		bool IsSaved(const SerializedField& field) const override;
		bool IsShown(const SerializedField& field) const override;

	private:
		// Fields are saved by place: this keeps place 0, where older files have
		// a direction, which OnFieldRead turns into the Transform's rotation.
		Serial<glm::vec3> m_savedDirection;

	public:
		Serial<glm::vec3> color = glm::vec3(1.0f, 1.0f, 1.0f);
		Serial<float> intensity = 1.0f;
		Serial<float> ambient = 0.25f;

		#pragma endregion

		#pragma region Shadows

		// Off still allocates the map, cleared to nothing in shadow: a shader
		// that declares the sampler has to have a depth texture behind it.
		Serial<bool> castShadows = true;
		// Clamped to what the driver can allocate.
		Serial<int> shadowResolution = 2048;
		Serial<glm::vec3> shadowCenter;
		Serial<float> shadowExtent = 8.0f;

		#pragma endregion

	private:
		#pragma region Shadow Map

		// Whether there is a shadow map of the current resolution to draw into.
		bool Allocate();
		void Release();

		// Draws what casts a shadow, or adds it to the batch to be drawn with others alike.
		void DrawCasters(GameObject& gameObject, MeshBatch& batch) const;

		// Readies a program to draw a mesh as seen from the light.
		void ReadyCaster(Mesh& mesh, uint32_t program) const;

		#pragma endregion

		#pragma region State

		uint32_t m_depth_texture = 0;

		// What was last asked for, failed or not, so a resolution the driver
		// refuses is reported once rather than every frame.
		int m_allocated_resolution = 0;

		glm::mat4 m_view_projection = glm::mat4(1.0f);

		#pragma endregion
	};
};

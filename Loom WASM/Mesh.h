#pragma once

#include "Loom API.h"

#include "Component.h"
#include "ShaderVariables.h"
#include "UVLayer.h"

#include "glm/glm.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Loom
{
	enum class CullFace;
	struct GameObject;
	struct Material;
	struct MeshBatch;
	struct Renderer;
	struct Skin;

	struct LOOM_API Mesh : Component<Mesh, "Rendering">
	{
		#pragma region Construction

		// The GL values, spelled out so this header does not have to pull in GL.
		enum Primitive : uint32_t
		{
			Points = 0x0000,
			Lines = 0x0001,
			LineLoop = 0x0002,
			LineStrip = 0x0003,
			Triangles = 0x0004,
			TriangleStrip = 0x0005,
			TriangleFan = 0x0006,
		};

		enum DrawType : uint32_t
		{
			Stream = 0x88E0,
			Static = 0x88E4,
			Dynamic = 0x88E8,
		};

		Mesh(Primitive primitive = Triangles);
		~Mesh();

		#pragma endregion

		#pragma region Drawing

		// Whether there is a material with a shader to draw with, finding the
		// GameObject's material the first time it is asked. Every pass checks
		// this, so a mesh nothing can draw is invisible to all of them.
		bool IsDrawable();

		void OnRender() override;

		// Draws the vertices with the given program, under the GameObject's
		// world matrix (as u_model) and its seed (as u_seed), which is how a
		// pass that is not the material's (the shadow pass) draws the same
		// geometry. A shader that declares no u_model draws the vertices
		// untransformed. A Skin on the GameObject bends them, and
		// m_textureCoordinates go with them as aUV, m_normals as aNormal,
		// m_colors as aColor and the UV layers as UV_<id>. The renderer keeps
		// them between draws, and they are handed over again only once one of
		// those fields has changed, or the Skin has moved them again on the
		// CPU. A Skin bending them on the GPU hands over only its joints, as
		// u_joints, to a program from ProgramFor.
		void Draw(uint32_t program);

		// The same under a world matrix the caller has already.
		void Draw(uint32_t program, const glm::mat4& world);

		// Of a shader's program and its skinned twin, the one to draw this
		// mesh with: the twin while a Skin bends it on the GPU.
		uint32_t ProgramFor(uint32_t program, uint32_t skinned);

		// The faces to leave out to draw only the far side of a closed mesh,
		// whose every edge two of its triangles share wound alike, from any
		// view: those its world matrix turns outward. None for an open mesh.
		CullFace FarSide();

		// The faces to leave out of a light's shadow map. A closed mesh casts
		// from its far side, which its lit near side then never falls behind.
		// An open one leaves out those its material hides, so light passes them.
		CullFace ShadowCull();

		// Gives the program the mesh's material, the scene's view and the faces
		// its material culls, as its own pass does before drawing it. The caller
		// sets it back to none after drawing.
		static void Ready(Mesh& mesh, uint32_t program);

		// Culls the faces its material leaves out, seen through its world
		// matrix. The caller sets it back to none after drawing.
		void CullHiddenSide();

		// Draws the meshes farthest from Camera::current first, writing no
		// depth, so each blends over everything behind it.
		static void DrawTransparent(const std::vector<Mesh*>& meshes);

		// While Scene::Render points this at a list, a mesh whose shader has
		// transparency on goes onto it rather than being drawn, so it can be
		// drawn after everything opaque.
		static inline std::vector<Mesh*>* transparent = nullptr;

		// While Scene::Render points this at a batch, an opaque mesh that can
		// be drawn as an instance joins it rather than being drawn.
		static inline MeshBatch* batch = nullptr;

		#pragma endregion

		#pragma region UV Layers

		// A raw layer of values, one tuple a vertex, which a vertex stage
		// declaring UV_<id> with the same types in the same order reads back:
		// SetUV<float, glm::vec3>(1, values) for UV_1<float weight, vec3 tint>.
		// Drawn while it holds one for every vertex; a stage reading a layer
		// the mesh lacks reads zeros. Any number of layers can be set, and a
		// stage reads up to Renderer::UVLayerLocations of four words at once.
		template <typename... Ts>
			requires (sizeof...(Ts) > 1)
		void SetUV(uint32_t id, const std::vector<std::tuple<Ts...>>& values)
		{
			SetUVWords({ id, UVWordsOf<Ts...>, PackUV(values) });
		};

		// The same for a layer of one type, read as UV_<id><T>, so that a
		// braced list of them is not also a list of one-element tuples.
		template <typename T>
		void SetUV(uint32_t id, const std::vector<T>& values)
		{
			SetUVWords({ id, UVWords<T>::count, PackUV(values) });
		};

		// Sets a layer already packed into words, in place of any with its id.
		void SetUVWords(const UVLayer& layer);

		// Sets these layers in place of every one the mesh holds.
		void SetUVLayers(std::vector<UVLayer> layers);

		// Takes away the layer with the id, if there is one.
		void ClearUV(uint32_t id);

		// The layers set, by id.
		std::vector<UVLayer> UVLayers() const;

		#pragma endregion

		#pragma region Editor

		void OnGui() override;

		// Leaves a generated mesh's geometry out of what is written.
		bool IsSaved(const SerializedField& field) const override;

		// Leaves the geometry to Summary, and the material to its own
		// component while it is the GameObject's.
		bool IsShown(const SerializedField& field) const override;

		// The geometry in one line: its vertices, the attributes they carry,
		// and whether a script generates them.
		std::string Summary() const;

		#pragma endregion

		#pragma region Fields

		Serial<Material*> material;
		Serial<Primitive> primitive_id;
		Serial<DrawType> m_draw_type = Static;
		Serial<std::vector<float>> m_vertices;

		// This mesh's values for its material's per-instance shader variables.
		Serial<UniformValues> variables;

		// Two floats a vertex, drawn as aUV, when there is a pair for every
		// vertex. Last, so the fields before it keep their places in scenes
		// saved without it.
		Serial<std::vector<float>> m_textureCoordinates;

		// Three floats a vertex, drawn as aNormal, when there are three for
		// every vertex; shading lights each face flat without them. After
		// m_textureCoordinates for the same reason.
		Serial<std::vector<float>> m_normals;

		// Four floats a vertex, drawn as aColor, when there are four for
		// every vertex; aColor reads white without them. After m_normals for
		// the same reason.
		Serial<std::vector<float>> m_colors;

		// The raw UV layers, each written as its id, its words a vertex, its
		// vertices, then its words. After m_colors for the same reason.
		Serial<std::vector<unsigned int>, "UV Layers"> m_uvLayers;

		std::vector<uint32_t> m_indices;

		// On, the vertices, texture coordinates, normals, colours and UV layers are made by a
		// script as it runs, such as ground grown from a seed: never written
		// to a scene or prefab, so neither saved nor compared with a prefab's.
		// Not saved itself, since the script sets it again as it makes them
		// again, once the mesh is read back.
		bool m_generated = false;

		// Drawn in place of m_vertices while it holds as many floats. What a
		// Skin bends the vertices into; never saved.
		std::vector<float> m_deformed;

		// The same for m_normals.
		std::vector<float> m_deformedNormals;

		#pragma endregion

	private:
		friend struct MeshBatch;

		#pragma region Drawing

		// Hands the renderer the vertices again once they have changed. False
		// when there is nothing it can draw.
		bool Keep(Renderer& renderer);

		// The Skin bending this mesh on the GPU, or null when none does: the
		// mesh has none, it does not fit the GPU, or the material's shader has
		// no skinned twin for its program or its shadow program.
		Skin* GpuSkin();

		// The Skin on its GameObject, looked for again only once that object's
		// components have changed, since every pass asks.
		Skin* Bender();

		// Whether a batch can take it as it stands, with nothing of it to find
		// again or hand the renderer first: MeshBatch::Add would take it and
		// change nothing. Gives what its material's variables and its own hash
		// to. Changes nothing itself, so any thread may ask while none writes.
		bool Settled(const Renderer& renderer, uint64_t& materialValues, uint64_t& meshValues) const;

		Skin* m_bender = nullptr;
		std::optional<unsigned long long> m_benderChanges;

		// The faces its material leaves out, seen through its world matrix.
		CullFace HiddenSide();

		#pragma endregion

		#pragma region Kept Vertices

		// The frame m_deformed was bent for, so the passes after the first in
		// a frame draw what it bent.
		unsigned long long m_deformedFrame = 0;

		// What the GPU bends the vertices by this frame, while a Skin bends
		// them there.
		std::vector<glm::mat4> m_joints;

		// Goes up each time the Skin bends m_deformed differently, so a pose
		// held still is not handed to the renderer again.
		unsigned long long m_deformedVersion = 0;

		// The versions of the fields the renderer's vertices are made from.
		struct FieldVersions
		{
			unsigned long long vertices = 0;
			unsigned long long textureCoordinates = 0;
			unsigned long long normals = 0;
			unsigned long long colors = 0;
			unsigned long long uvLayers = 0;
			unsigned long long drawType = 0;
			unsigned long long primitive = 0;

			bool operator==(const FieldVersions&) const = default;
		};

		// Each frame asks for them for every mesh, so they are only looked up
		// again once something of this mesh has changed.
		const FieldVersions& Versions();

		FieldVersions m_versions;
		std::optional<unsigned long long> m_versionsChanges;

		HashedValues m_variablesHash;

		// What the renderer was last handed, by the versions of the fields it
		// was made from, whether the Skin bent them and into which pose, and
		// while the GPU bends them, the influences and joints they were packed by.
		struct Handed
		{
			FieldVersions fields;
			bool deformed = false;
			unsigned long long deformedVersion = 0;
			bool skinned = false;
			unsigned long long influences = 0;
			unsigned long long joints = 0;

			bool operator==(const Handed&) const = default;
		};

		// The vertices as the renderer keeps them, which renderer that is, and
		// what it was handed.
		uint32_t m_kept = 0;
		Renderer* m_keeper = nullptr;
		Handed m_handed;

		// The vertices last handed over, laid out as the renderer reads them,
		// kept while a Skin bends them so each pose fills it again in place.
		std::vector<float> m_interleaved;

		// What the vertices last handed over hash to, so meshes handing over
		// the same can be drawn as instances of one, or 0 when they never can
		// be. Only the hashes are compared, so two meshes whose vertices differ
		// but hash alike, a chance in 2^64, would draw as one.
		uint64_t m_geometry = 0;

		#pragma endregion

		#pragma region Far Side

		// What FarSide answers before the world matrix, and the sum of the
		// versions of m_vertices and primitive_id it was found for.
		CullFace m_farSide{ };
		std::optional<unsigned long long> m_farSideVersion;

		#pragma endregion
	};

	#pragma region Batching

	/**
	* Loom::MeshBatch
	* - Opaque meshes a pass draws together once it has found them all, one
	*   draw for each lot that differ only in their transform and colour: the
	*   same vertices, shader and material otherwise
	* - A mesh joins only when its shader has an instanced program for the
	*   pass, and its vertices are set to stay and are not bent by a Skin
	*/
	struct LOOM_API MeshBatch
	{
		// Readies a program to draw a mesh, as the pass would before drawing it alone.
		typedef std::function<void(Mesh& mesh, uint32_t program)> Ready;

		// Whether the mesh joined, to be drawn under world with program, or
		// with instanced among others alike.
		bool Add(Mesh& mesh, uint32_t program, uint32_t instanced, const glm::mat4& world);

		// Draws what joined and empties the batch.
		void Draw(const Ready& ready);

		// What a walk gathers for.
		enum Pass
		{
			// What the camera sees, by each shader's own programs.
			Seen,

			// What casts a shadow, by each shader's shadow programs.
			Shadows
		};

		// Draws an object's own components under world as the pass does one
		// at a time, joining the batch those that can. On the calling thread.
		typedef std::function<void(GameObject& object, const glm::mat4& world)> Alone;

		// Walks the object, under a parent whose world matrix is above, and
		// all beneath it, but for the disabled and hidden and what is under
		// those, handing each to alone, parents before children. A crowd of
		// children is walked in pieces on Jobs' threads at once, where each
		// object whose meshes are all settled joins straight away and only
		// the rest are handed to alone, once the pieces are done and in their
		// order, so every frame draws in the same order.
		void Gather(GameObject& object, const glm::mat4& above, Pass pass, const Alone& alone);

	private:
		// Meshes drawn together: alone with program, or as instances with
		// instanced. Mirrored when their world matrices turn their winding over.
		struct Lot
		{
			uint32_t program;
			uint32_t instanced;
			bool mirrored;

			// The one that began the lot, which those after it are alike.
			Mesh* first;
			size_t count;

			// What its material's variables and its own hash to.
			uint64_t materialValues;
			uint64_t meshValues;

			// What it is found by in m_byKey.
			uint64_t key;

			// Each one's model matrix, colour and seed.
			std::vector<float> instances;
		};

		// Whether the mesh, mirrored or not, whose material's and own variables
		// hash to these, can be drawn as one of the lot.
		static bool Alike(const Lot& lot, const Mesh& mesh, uint32_t program, bool mirrored, uint64_t materialValues, uint64_t meshValues);

		// Adds the mesh under world to the lot's instances.
		static void Join(Lot& lot, const Mesh& mesh, const glm::mat4& world);

		// A mesh on its way into a lot, with what Alike tells lots apart by.
		struct Joining
		{
			Mesh* mesh;
			uint32_t program;
			uint32_t instanced;
			uint64_t materialValues;
			uint64_t meshValues;
		};

		// Adds the mesh under world to the lot it is alike, or to a new one
		// whose instances come from spares.
		void Join(const Joining& joining, const glm::mat4& world, std::vector<std::vector<float>>& spares);

		// The lot the mesh is alike, or a new one found by key.
		Lot& LotFor(const Joining& joining, bool mirrored, uint64_t key, std::vector<std::vector<float>>& spares);

		// As a piece: walks the object and all beneath it as Gather does, on
		// any thread. sorted, a transparent mesh is left for the pass to sort.
		void GatherSettled(GameObject& object, const glm::mat4& above, Pass pass, bool sorted, const Renderer& renderer);

		// As a piece: whether the object's own meshes are all there is of it
		// for the pass and all settled, and so joined.
		bool JoinSettled(const GameObject& object, const glm::mat4& world, Pass pass, bool sorted, const Renderer& renderer);

		// Moves what a piece gathered into the batch's own lots, emptying it.
		void Take(MeshBatch& piece);

		// In the order their first meshes joined.
		std::vector<Lot> m_lots;

		// Into m_lots, by what their meshes' geometry, program and primitive hash to.
		std::unordered_multimap<uint64_t, size_t> m_byKey;

		// The emptied instances of lots drawn before, which the next lots
		// fill rather than grow their own from nothing. Every batch shares
		// them, since a pass makes a batch of its own each frame.
		static std::vector<std::vector<float>> spare;

		// The batches the pieces of a crowd fill, one a piece, kept from walk
		// to walk for what they have grown to. Each takes its lots' instances
		// from its own m_spare, since the pieces fill at once.
		static std::vector<MeshBatch> pieces;

		std::vector<std::vector<float>> m_spare;

		// As a piece: the objects left for Alone, each with its world matrix.
		std::vector<std::pair<GameObject*, glm::mat4>> m_alone;

		// As a piece: an object's meshes while they are all found to be settled.
		std::vector<Joining> m_found;
	};

	#pragma endregion
};

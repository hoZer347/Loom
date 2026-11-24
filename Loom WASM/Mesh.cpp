#include "Mesh.h"

#include "Camera.h"
#include "Engine.h"
#include "OpenGL.h"
#include "Renderer.h"
#include "Shaders.h"
#include "Material.h"
#include "GameObject.h"
#include "Jobs.h"
#include "Profiler.h"
#include "Scene.h"
#include "Skin.h"
#include "Utilities/Clock.h"

#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cstring>
#include <iostream>
#include <optional>
#include <unordered_set>
#include <utility>


namespace Loom
{
	static_assert(Mesh::Points == GL_POINTS);
	static_assert(Mesh::Lines == GL_LINES);
	static_assert(Mesh::LineLoop == GL_LINE_LOOP);
	static_assert(Mesh::LineStrip == GL_LINE_STRIP);
	static_assert(Mesh::Triangles == GL_TRIANGLES);
	static_assert(Mesh::TriangleStrip == GL_TRIANGLE_STRIP);
	static_assert(Mesh::TriangleFan == GL_TRIANGLE_FAN);

	static_assert(Mesh::Stream == GL_STREAM_DRAW);
	static_assert(Mesh::Static == GL_STATIC_DRAW);
	static_assert(Mesh::Dynamic == GL_DYNAMIC_DRAW);

	namespace
	{
		// Floats a vertex's position takes in m_vertices.
		constexpr size_t POSITION_COMPONENTS = 3;

		#pragma region Instances

		// What each instance MeshBatch hands over holds: its model matrix, its colour, then its seed.
		constexpr size_t MODEL_FLOATS = sizeof(glm::mat4) / sizeof(float);
		constexpr size_t COLOR_FLOATS = sizeof(glm::vec3) / sizeof(float);
		constexpr size_t SEED_FLOATS = 1;

		static_assert(MODEL_FLOATS + COLOR_FLOATS + SEED_FLOATS == Renderer::FloatsPerInstance);

		#pragma endregion

		#pragma region Hashing

		// splitmix64's finaliser.
		constexpr uint64_t SPLITMIX_FIRST = 0xBF58476D1CE4E5B9ull;
		constexpr uint64_t SPLITMIX_SECOND = 0x94D049BB133111EBull;
		constexpr int SPLITMIX_SHIFT_FIRST = 30;
		constexpr int SPLITMIX_SHIFT_SECOND = 27;
		constexpr int SPLITMIX_SHIFT_LAST = 31;

		// As many of the hash's top bits as a float holds exactly, over one past the most they make.
		constexpr int SEED_BITS = 24;
		constexpr float SEED_SCALE = 1.0f / (float)(1u << SEED_BITS);

		// 64 bit FNV-1a's.
		constexpr uint64_t FNV_OFFSET_BASIS = 14695981039346656037ull;
		constexpr uint64_t FNV_PRIME = 1099511628211ull;

		// As many children as are worth walking on several threads.
		constexpr size_t CROWD = 256;

		// A crowd is cut finer than a piece a core, so a thread that falls
		// behind leaves the others the pieces it has not started.
		constexpr size_t PIECES_PER_CORE = 4;
		constexpr size_t SMALLEST_PIECE = 16;

		// FNV-1a, a 32 bit value at a time.
		uint64_t Mixed(uint64_t hash, uint32_t value)
		{
			return (hash ^ value) * FNV_PRIME;
		};

		// Both halves of a 64 bit value.
		uint64_t MixedWide(uint64_t hash, uint64_t value)
		{
			return Mixed(Mixed(hash, (uint32_t)value), (uint32_t)(value >> (sizeof(uint32_t) * CHAR_BIT)));
		};

		// u_seed from the guid, so a saved GameObject keeps its seed.
		float Seed(const GameObject& gameObject)
		{
			const Guid& guid = gameObject.GetGuid();
			uint64_t hash = guid.high ^ guid.low;

			hash = (hash ^ (hash >> SPLITMIX_SHIFT_FIRST)) * SPLITMIX_FIRST;
			hash = (hash ^ (hash >> SPLITMIX_SHIFT_SECOND)) * SPLITMIX_SECOND;
			hash ^= hash >> SPLITMIX_SHIFT_LAST;

			return (float)(hash >> (sizeof(hash) * CHAR_BIT - SEED_BITS)) * SEED_SCALE;
		};

		uint64_t Hashed(const std::vector<float>& vertices, const VertexLayout& layout)
		{
			uint64_t hash = Mixed(FNV_OFFSET_BASIS, (uint32_t)layout.format);

			for (const UVLayout& layer : layout.layers)
				hash = Mixed(Mixed(hash, layer.id), layer.words);

			for (const float value : vertices)
				hash = Mixed(hash, std::bit_cast<uint32_t>(value));

			return hash;
		};

		#pragma endregion

		#pragma region Far Side

		constexpr size_t TRIANGLE_CORNERS = 3;
		constexpr int EDGE_SHIFT = 32;

		typedef std::array<uint32_t, POSITION_COMPONENTS> Position;

		struct PositionHash
		{
			size_t operator()(const Position& position) const
			{
				uint64_t hash = FNV_OFFSET_BASIS;

				for (const uint32_t bits : position)
					hash = Mixed(hash, bits);

				return (size_t)hash;
			};
		};

		// The faces a triangle list turns outward when every edge is shared by
		// two of its triangles wound alike, by the sign of the volume they
		// enclose, or None when one is not or they enclose nothing.
		CullFace Outward(const std::vector<float>& vertices)
		{
			const size_t corners = vertices.size() / POSITION_COMPONENTS;

			if (!corners || corners % TRIANGLE_CORNERS || vertices.size() % POSITION_COMPONENTS)
				return CullFace::None;

			std::unordered_map<Position, uint32_t, PositionHash> indices;
			std::vector<uint32_t> corner(corners);

			for (size_t i = 0; i < corners; i++)
			{
				Position position;

				// Adding zero turns -0 into 0, so the two meet.
				for (size_t axis = 0; axis < POSITION_COMPONENTS; axis++)
					position[axis] = std::bit_cast<uint32_t>(vertices[i * POSITION_COMPONENTS + axis] + 0.0f);

				corner[i] = indices.try_emplace(position, (uint32_t)indices.size()).first->second;
			};

			std::unordered_set<uint64_t> edges;
			edges.reserve(corners);
			double volume = 0.0;

			for (size_t first = 0; first < corners; first += TRIANGLE_CORNERS)
			{
				for (size_t i = 0; i < TRIANGLE_CORNERS; i++)
				{
					const uint64_t from = corner[first + i];
					const uint64_t to = corner[first + (i + 1) % TRIANGLE_CORNERS];

					if (!edges.insert(from << EDGE_SHIFT | to).second)
						return CullFace::None;
				};

				const glm::dvec3 a = glm::make_vec3(&vertices[first * POSITION_COMPONENTS]);
				const glm::dvec3 b = glm::make_vec3(&vertices[(first + 1) * POSITION_COMPONENTS]);
				const glm::dvec3 c = glm::make_vec3(&vertices[(first + 2) * POSITION_COMPONENTS]);

				volume += glm::dot(a, glm::cross(b, c));
			};

			for (const uint64_t edge : edges)
				if (!edges.contains(edge << EDGE_SHIFT | edge >> EDGE_SHIFT))
					return CullFace::None;

			return volume > 0.0 ? CullFace::Front : volume < 0.0 ? CullFace::Back : CullFace::None;
		};

		#pragma endregion

		#pragma region UV Layers

		// Each layer starts with its id, its words a vertex, then its vertices.
		constexpr size_t LAYER_ID = 0;
		constexpr size_t LAYER_WORDS = 1;
		constexpr size_t LAYER_VERTICES = 2;
		constexpr size_t LAYER_HEADER = 3;

		// Calls found with each whole layer and where its words start and end.
		template <typename Found>
		void EachLayer(const std::vector<unsigned int>& words, const Found& found)
		{
			for (size_t at = 0; at + LAYER_HEADER <= words.size(); )
			{
				const size_t length = (size_t)words[at + LAYER_WORDS] * words[at + LAYER_VERTICES];
				const size_t first = at + LAYER_HEADER;

				if (length > words.size() - first)
					return;

				found(words[at + LAYER_ID], words[at + LAYER_WORDS], first, first + length);
				at = first + length;
			};
		};

		// As many whole vertices as the layer holds.
		void AppendLayer(std::vector<unsigned int>& words, const UVLayer& layer)
		{
			const size_t vertices = layer.words ? layer.values.size() / layer.words : 0;

			words.insert(words.end(), { layer.id, layer.words, (unsigned int)vertices });
			words.insert(words.end(), layer.values.begin(), layer.values.begin() + vertices * layer.words);
		};

		// The layer's span with its id, or where it would go.
		std::pair<size_t, size_t> LayerAt(const std::vector<unsigned int>& words, uint32_t id)
		{
			std::optional<std::pair<size_t, size_t>> at;
			size_t end = 0;

			EachLayer(words, [&at, &end, id](uint32_t other, uint32_t, size_t first, size_t last)
			{
				if (!at && other >= id)
					at = { first - LAYER_HEADER, other == id ? last : first - LAYER_HEADER };

				end = last;
			});

			return at.value_or(std::pair{ end, end });
		};

		#pragma endregion
	};

	#pragma region Construction

	Mesh::Mesh(Primitive primitive)
	{
		primitive_id = primitive;
	};

	Mesh::~Mesh()
	{
		// A renderer gone took what it kept with it.
		if (m_kept && m_keeper == Renderer::Get())
			m_keeper->DestroyVertices(m_kept);
	};

	#pragma endregion

	#pragma region Drawing

	bool Mesh::IsDrawable()
	{
		if (material == nullptr)
			material = m_gameObject->GetComponent<Material>();

		// No material yet, as with a mesh just added in the editor.
		if (material == nullptr)
			return false;

		material->PickUpShader();

		return material->shader != nullptr;
	};

	void Mesh::OnRender()
	{
		if (!IsDrawable())
			return;

		if (transparent && material->shader->settings.transparency)
		{
			transparent->push_back(this);
			return;
		};

		const uint32_t program = ProgramFor(material->shader->id, material->shader->skinned_id);

		const glm::mat4 world = m_gameObject->DrawnMatrix();

		if (batch && batch->Add(*this, program, material->shader->instanced_id, world))
			return;

		Ready(*this, program);
		Draw(program, world);

		Renderer* renderer = Renderer::Get();

		if (renderer && material->sides != Material::Both)
			renderer->SetCullFace(CullFace::None);
	};

	void Mesh::Ready(Mesh& mesh, uint32_t program)
	{
		mesh.material->Apply(program, &*std::as_const(mesh.variables));
		Scene::ApplyView(program);
		mesh.CullHiddenSide();
	};

	void Mesh::CullHiddenSide()
	{
		Renderer* renderer = Renderer::Get();

		if (!renderer)
			return;

		renderer->SetCullFace(HiddenSide());
	};

	CullFace Mesh::HiddenSide()
	{
		const bool mirrored = material->sides != Material::Both && glm::determinant(glm::mat3(m_gameObject->WorldMatrix())) < 0.0f;

		return material->Culled(mirrored);
	};

	void Mesh::Draw(uint32_t program)
	{
		Draw(program, m_gameObject->DrawnMatrix());
	};

	void Mesh::Draw(uint32_t program, const glm::mat4& world)
	{
		Renderer* renderer = Renderer::Get();

		if (!renderer || !Keep(*renderer))
			return;

		renderer->SetUniform(program, "u_model", world);
		renderer->SetUniform(program, "u_seed", Seed(*m_gameObject));

		if (m_handed.skinned)
			renderer->SetUniforms(program, "u_joints", m_joints.data(), m_joints.size());

		renderer->DrawVertices(program, *std::as_const(primitive_id), m_kept);
	};

	uint32_t Mesh::ProgramFor(uint32_t program, uint32_t skinned)
	{
		return GpuSkin() ? skinned : program;
	};

	const Mesh::FieldVersions& Mesh::Versions()
	{
		const unsigned long long changes = Changes();

		if (m_versionsChanges != changes)
		{
			m_versions = {
				VersionOf(&m_vertices),
				VersionOf(&m_textureCoordinates),
				VersionOf(&m_normals),
				VersionOf(&m_colors),
				VersionOf(&m_uvLayers),
				VersionOf(&m_draw_type),
				VersionOf(&primitive_id) };

			m_versionsChanges = changes;
		};

		return m_versions;
	};

	CullFace Mesh::FarSide()
	{
		const FieldVersions& versions = Versions();
		const unsigned long long version = versions.vertices + versions.primitive;

		if (m_farSideVersion != version)
		{
			m_farSide = *std::as_const(primitive_id) == Triangles ? Outward(*std::as_const(m_vertices)) : CullFace::None;
			m_farSideVersion = version;
		};

		// A world matrix that mirrors the mesh turns its winding over.
		if (m_farSide == CullFace::None || glm::determinant(glm::mat3(m_gameObject->WorldMatrix())) >= 0.0f)
			return m_farSide;

		return m_farSide == CullFace::Front ? CullFace::Back : CullFace::Front;
	};

	CullFace Mesh::ShadowCull()
	{
		const CullFace farSide = FarSide();

		return farSide != CullFace::None ? farSide : HiddenSide();
	};

	Skin* Mesh::Bender()
	{
		const unsigned long long changes = m_gameObject->ComponentChanges();

		if (m_benderChanges != changes)
		{
			m_bender = m_gameObject->GetComponent<Skin>();
			m_benderChanges = changes;
		};

		return m_bender;
	};

	bool Mesh::Settled(const Renderer& renderer, uint64_t& materialValues, uint64_t& meshValues) const
	{
		const Material* const drawn = *material;

		if (!drawn || !drawn->shader)
			return false;

		const unsigned long long changes = Changes();
		const std::optional<uint64_t> ofMaterial = drawn->KnownVariablesHash();
		const std::optional<uint64_t> ofMesh = m_variablesHash.Known(changes);

		// What Add, Keep, Bender and Versions each look at, as they last left it.
		if (!ofMaterial ||
			!ofMesh ||
			!m_indices.empty() ||
			*m_draw_type != Static ||
			m_kept == 0 ||
			m_keeper != &renderer ||
			m_handed.deformed ||
			m_handed.skinned ||
			!m_deformed.empty() ||
			!m_deformedNormals.empty() ||
			!m_joints.empty() ||
			m_bender ||
			m_benderChanges != m_gameObject->ComponentChanges() ||
			m_versionsChanges != changes ||
			!(m_handed.fields == m_versions))
			return false;

		materialValues = *ofMaterial;
		meshValues = *ofMesh;

		return true;
	};

	Skin* Mesh::GpuSkin()
	{
		Skin* skin = Bender();

		if (!skin || !IsDrawable())
			return nullptr;

		const Shader& shader = *material->shader;

		if (!shader.skinned_id || (shader.shadow_id && !shader.shadow_skinned_id) || !skin->FitsGpu(*this))
			return nullptr;

		return skin;
	};

	bool Mesh::Keep(Renderer& renderer)
	{
		if (m_indices.size())
		{
			// Indexed drawing is not wired up yet, so it warns once.
			static bool warned = false;

			if (!warned)
			{
				warned = true;
				std::cerr << "Mesh: indexed drawing is not supported yet" << std::endl;
			};

			return false;
		};

		// What the rest comes to for a mesh no Skin bends, kept by this renderer with nothing changed since.
		if (m_kept != 0 &&
			m_keeper == &renderer &&
			!m_handed.deformed &&
			!m_handed.skinned &&
			m_deformed.empty() &&
			m_deformedNormals.empty() &&
			m_joints.empty() &&
			!Bender() &&
			m_handed.fields == Versions())
			return true;

		constexpr size_t UV_COMPONENTS = 2;
		constexpr size_t NORMAL_COMPONENTS = 3;
		constexpr size_t COLOR_COMPONENTS = 4;

		// Enough vertices a job that handing them out costs little beside copying them.
		constexpr size_t VERTEX_GRAIN = 1024;

		Skin* const gpuSkin = GpuSkin();

		if (Skin* skin = Bender())
		{
			if (m_deformed.size() != std::as_const(m_vertices)->size() || m_deformedFrame != Time::FrameCount())
			{
				if (gpuSkin ? skin->Shape(*this) : skin->Deform(*this))
					m_deformedVersion++;

				m_deformedFrame = Time::FrameCount();

				if (gpuSkin)
					m_joints = skin->JointMatrices(*this);
				else m_joints.clear();
			};
		}
		else
		{
			m_deformed.clear();
			m_deformedNormals.clear();
			m_joints.clear();
		};

		// Read through const, so looking does not count as changing them.
		const std::vector<float>& vertices = *std::as_const(m_vertices);
		const std::vector<float>& textureCoordinates = *std::as_const(m_textureCoordinates);
		const std::vector<float>& declaredNormals = *std::as_const(m_normals);
		const std::vector<float>& colors = *std::as_const(m_colors);

		const bool deformed = m_deformed.size() == vertices.size();

		const Handed handed{
			Versions(),
			deformed,
			deformed ? m_deformedVersion : 0,
			gpuSkin != nullptr,
			gpuSkin ? gpuSkin->VersionOf(&gpuSkin->m_influences) : 0,
			gpuSkin ? gpuSkin->VersionOf(&gpuSkin->m_joints) : 0 };

		if (m_keeper != &renderer)
		{
			m_keeper = &renderer;
			m_kept = 0;
		};

		if (m_kept == 0 || handed != m_handed)
		{
			LOOM_STAGE("Mesh::Keep");

			if (m_kept == 0)
				m_kept = renderer.CreateVertices();

			m_handed = handed;

			const std::vector<float>& positions = deformed ? m_deformed : vertices;
			const std::vector<float>& normals = m_deformedNormals.size() == declaredNormals.size() ? m_deformedNormals : declaredNormals;
			const size_t count = positions.size() / POSITION_COMPONENTS;
			const bool hasUVs = textureCoordinates.size() == count * UV_COMPONENTS;
			const bool hasNormals = normals.size() == count * NORMAL_COMPONENTS;
			const bool hasColors = colors.size() == count * COLOR_COMPONENTS;

			VertexLayout layout = hasColors
				? VertexFormat::PositionUVNormalColor
				: hasNormals
					? VertexFormat::PositionUVNormal
					: hasUVs
						? VertexFormat::PositionUV
						: VertexFormat::Position;

			// Each layer with words for every vertex, read straight from m_uvLayers.
			struct Drawn
			{
				uint32_t words;
				const unsigned int* values;
			};

			const std::vector<unsigned int>& words = *std::as_const(m_uvLayers);
			std::vector<Drawn> layers;

			EachLayer(words, [&count, &layers, &layout, &words](uint32_t id, uint32_t perVertex, size_t first, size_t last)
			{
				if (id != Skin::UV_LAYER && perVertex && last - first == count * perVertex)
				{
					layers.push_back({ perVertex, words.data() + first });
					layout.layers.push_back({ id, perVertex });
				};
			});

			const std::vector<uint32_t> influences = gpuSkin ? gpuSkin->GpuInfluences() : std::vector<uint32_t>();

			if (gpuSkin)
			{
				layers.push_back({ (uint32_t)Skin::FLOATS_PER_INFLUENCE, influences.data() });
				layout.layers.push_back({ Skin::UV_LAYER, (uint32_t)Skin::FLOATS_PER_INFLUENCE });
			};

			// Only vertices that can join a batch are worth hashing.
			const bool batchable = *std::as_const(m_draw_type) == Static && !deformed;

			if (layout == VertexFormat::Position)
			{
				renderer.SetVertices(m_kept, positions.data(), count, *std::as_const(m_draw_type), layout);
				m_geometry = batchable ? Hashed(positions, layout) : 0;
			}
			else
			{
				constexpr float NO_NORMAL[NORMAL_COMPONENTS] = { };
				const size_t stride = FloatsPerVertex(layout);

				std::vector<float> handedOnce;
				std::vector<float>& interleaved = deformed && !gpuSkin ? m_interleaved : handedOnce;
				interleaved.resize(count * stride);

				if (!deformed || gpuSkin)
					m_interleaved = { };

				Jobs::For(count, VERTEX_GRAIN,
					[&hasNormals, &hasColors, &layers, &stride, &hasUVs, &interleaved, &layout, &textureCoordinates, &colors, &positions, &NO_NORMAL, &normals](size_t, size_t begin, size_t end)
					{
						float* out = interleaved.data() + begin * stride;

						for (size_t i = begin; i < end; i++)
						{
							out = std::copy_n(positions.data() + i * POSITION_COMPONENTS, POSITION_COMPONENTS, out);

							// Without texture coordinates, aUV reads the position's x and y.
							if (layout.format != VertexFormat::Position)
								out = std::copy_n(hasUVs ? textureCoordinates.data() + i * UV_COMPONENTS : positions.data() + i * POSITION_COMPONENTS, UV_COMPONENTS, out);

							// With colours and no normals, aNormal reads zeros.
							if (hasNormals)
								out = std::copy_n(normals.data() + i * NORMAL_COMPONENTS, NORMAL_COMPONENTS, out);
							else if (hasColors)
								out = std::copy_n(NO_NORMAL, NORMAL_COMPONENTS, out);

							if (hasColors)
								out = std::copy_n(colors.data() + i * COLOR_COMPONENTS, COLOR_COMPONENTS, out);

							// Copied as bytes, so each word's bits arrive as they were.
							for (const Drawn& layer : layers)
							{
								std::memcpy(out, layer.values + i * layer.words, layer.words * sizeof(uint32_t));
								out += layer.words;
							};
						};
					});

				renderer.SetVertices(m_kept, interleaved.data(), count, *std::as_const(m_draw_type), layout);
				m_geometry = batchable ? Hashed(interleaved, layout) : 0;
			};
		};

		return true;
	};

	void Mesh::DrawTransparent(const std::vector<Mesh*>& meshes)
	{
		Renderer* renderer = Renderer::Get();

		if (meshes.empty() || !renderer)
			return;

		// Clip space depth does not depend on the aspect ratio.
		constexpr float ANY_ASPECT = 1.0f;

		const glm::mat4 viewProjection = Camera::current
			? Camera::current->ViewProjection(ANY_ASPECT)
			: glm::mat4(1.0f);

		std::vector<std::pair<float, Mesh*>> byDepth;
		byDepth.reserve(meshes.size());

		for (Mesh* mesh : meshes)
			byDepth.emplace_back((viewProjection * mesh->m_gameObject->WorldMatrix()[3]).z, mesh);

		std::stable_sort(byDepth.begin(), byDepth.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

		// Depth first, so only the nearest surface blends over what is behind.
		renderer->SetDepthTestEqual(true);

		for (const auto& [depth, mesh] : byDepth)
		{
			renderer->SetColorWrite(false);
			mesh->OnRender();
			renderer->SetColorWrite(true);
			mesh->OnRender();
		};

		renderer->SetDepthTestEqual(false);
	};

	#pragma endregion

	#pragma region UV Layers

	void Mesh::SetUVWords(const UVLayer& layer)
	{
		std::vector<unsigned int>& words = *m_uvLayers;
		const auto [first, last] = LayerAt(words, layer.id);
		const size_t vertices = layer.words ? layer.values.size() / layer.words : 0;
		const size_t length = LAYER_HEADER + vertices * layer.words;

		if (length > last - first)
			words.insert(words.begin() + last, length - (last - first), 0u);
		else
			words.erase(words.begin() + first + length, words.begin() + last);

		words[first + LAYER_ID] = layer.id;
		words[first + LAYER_WORDS] = layer.words;
		words[first + LAYER_VERTICES] = (unsigned int)vertices;
		std::copy_n(layer.values.begin(), vertices * layer.words, words.begin() + first + LAYER_HEADER);
	};

	void Mesh::SetUVLayers(std::vector<UVLayer> layers)
	{
		std::ranges::sort(layers, { }, &UVLayer::id);

		std::vector<unsigned int>& words = *m_uvLayers;
		words.clear();

		for (const UVLayer& layer : layers)
			AppendLayer(words, layer);
	};

	void Mesh::ClearUV(uint32_t id)
	{
		std::vector<unsigned int>& words = *m_uvLayers;
		const auto [first, last] = LayerAt(words, id);

		words.erase(words.begin() + first, words.begin() + last);
	};

	std::vector<UVLayer> Mesh::UVLayers() const
	{
		const std::vector<unsigned int>& words = *std::as_const(m_uvLayers);
		std::vector<UVLayer> layers;

		EachLayer(words, [&layers, &words](uint32_t id, uint32_t perVertex, size_t first, size_t last)
		{
			if (perVertex)
				layers.push_back({ id, perVertex, { words.begin() + first, words.begin() + last } });
		});

		return layers;
	};

	#pragma endregion

	#pragma region Editor

	bool Mesh::IsSaved(const SerializedField& field) const
	{
		if (!m_generated)
			return true;

		return field.data != &*m_vertices &&
			field.data != &*m_textureCoordinates &&
			field.data != &*m_normals &&
			field.data != &*m_colors &&
			field.data != &*m_uvLayers;
	};

	bool Mesh::IsShown(const SerializedField& field) const
	{
		if (field.data == &*material)
		{
			const Material* own = m_gameObject->GetComponent<Material>();

			return own == nullptr || *std::as_const(material) != own;
		};

		return field.data != &*m_vertices &&
			field.data != &*m_textureCoordinates &&
			field.data != &*m_normals &&
			field.data != &*m_colors &&
			field.data != &*m_uvLayers;
	};

	std::string Mesh::Summary() const
	{
		const size_t vertices = std::as_const(m_vertices)->size() / POSITION_COMPONENTS;

		std::string summary = std::to_string(vertices) + (vertices == 1 ? " vertex" : " vertices");

		if (!m_indices.empty())
			summary += ", " + std::to_string(m_indices.size()) + " indices";

		if (!std::as_const(m_textureCoordinates)->empty())
			summary += ", UVs";

		if (!std::as_const(m_normals)->empty())
			summary += ", normals";

		if (!std::as_const(m_colors)->empty())
			summary += ", colours";

		for (const UVLayer& layer : UVLayers())
			summary += ", UV_" + std::to_string(layer.id);

		if (m_generated)
			summary += ", generated";

		return summary;
	};

	void Mesh::OnGui()
	{
		ImGui::TextDisabled("%s", Summary().c_str());

		if (!IsDrawable())
			return;

		const std::vector<ShaderVariable>& declared = material->shader->variables;

		const bool any = std::any_of(
			declared.begin(),
			declared.end(),
			[](const ShaderVariable& variable) { return variable.scope == UniformScope::Instance; });

		if (!any)
			return;

		ImGui::SeparatorText("Instance Variables");
		UniformValues values = variables;

		if (DrawShaderVariables(declared, UniformScope::Instance, values))
			variables = std::move(values);
	};

	#pragma endregion

	#pragma region Batching

	std::vector<std::vector<float>> MeshBatch::spare;

	bool MeshBatch::Add(Mesh& mesh, uint32_t program, uint32_t instanced, const glm::mat4& world)
	{
		Renderer* renderer = Renderer::Get();

		if (!instanced ||
			!renderer ||
			*std::as_const(mesh.m_draw_type) != Mesh::Static ||
			!mesh.Keep(*renderer) ||
			mesh.m_handed.deformed)
			return false;

		const uint64_t materialValues = (*std::as_const(mesh.material))->VariablesHash();
		const uint64_t meshValues = mesh.m_variablesHash.Of(*std::as_const(mesh.variables), mesh.Changes());

		Join({ &mesh, program, instanced, materialValues, meshValues }, world, spare);

		return true;
	};

	void MeshBatch::Join(const Joining& joining, const glm::mat4& world, std::vector<std::vector<float>>& spares)
	{
		const Mesh& mesh = *joining.mesh;
		const uint64_t key = MixedWide(MixedWide(Mixed(Mixed(mesh.m_geometry, joining.program), *mesh.primitive_id), joining.materialValues), joining.meshValues);
		const bool mirrored = glm::determinant(glm::mat3(world)) < 0.0f;

		Join(LotFor(joining, mirrored, key, spares), mesh, world);
	};

	MeshBatch::Lot& MeshBatch::LotFor(const Joining& joining, bool mirrored, uint64_t key, std::vector<std::vector<float>>& spares)
	{
		const auto [first, last] = m_byKey.equal_range(key);

		for (auto found = first; found != last; ++found)
			if (Alike(m_lots[found->second], *joining.mesh, joining.program, mirrored, joining.materialValues, joining.meshValues))
				return m_lots[found->second];

		m_byKey.emplace(key, m_lots.size());
		m_lots.push_back({ joining.program, joining.instanced, mirrored, joining.mesh, 0, joining.materialValues, joining.meshValues, key, {} });

		if (!spares.empty())
		{
			m_lots.back().instances = std::move(spares.back());
			spares.pop_back();
		};

		return m_lots.back();
	};

	std::vector<MeshBatch> MeshBatch::pieces;

	void MeshBatch::Gather(GameObject& object, const glm::mat4& above, Pass pass, const Alone& alone)
	{
		if (object.IsDisabled() || object.IsHidden())
			return;

		const glm::mat4 world = object.WorldMatrix(above);

		alone(object, world);

		const std::vector<GameObject*>& children = object.GetChildren();
		const Renderer* const renderer = Renderer::Get();

		if (children.size() < CROWD || !renderer)
		{
			for (GameObject* child : children)
				Gather(*child, world, pass, alone);

			return;
		};

		const size_t grain = std::max(SMALLEST_PIECE, children.size() / (Jobs::Cores() * PIECES_PER_CORE));
		const size_t count = Jobs::Chunks(children.size(), grain);
		const bool sorted = pass == Seen && Mesh::transparent;

		if (pieces.size() < count)
			pieces.resize(count);

		Jobs::For(
			children.size(),
			grain,
			[&children, &world, pass, sorted, renderer](size_t piece, size_t begin, size_t end)
			{
				for (size_t child = begin; child < end; child++)
					pieces[piece].GatherSettled(*children[child], world, pass, sorted, *renderer);
			});

		for (size_t piece = 0; piece < count; piece++)
		{
			Take(pieces[piece]);

			for (const auto& [left, under] : pieces[piece].m_alone)
				alone(*left, under);

			pieces[piece].m_alone.clear();
		};
	};

	void MeshBatch::GatherSettled(GameObject& object, const glm::mat4& above, Pass pass, bool sorted, const Renderer& renderer)
	{
		if (object.IsDisabled() || object.IsHidden())
			return;

		const glm::mat4 world = object.WorldMatrix(above);
		const bool own = pass == Shadows ? !object.GetCasters().empty() : object.Draws();

		if (own && !JoinSettled(object, world, pass, sorted, renderer))
			m_alone.push_back({ &object, world });

		for (GameObject* child : object.GetChildren())
			GatherSettled(*child, world, pass, sorted, renderer);
	};

	bool MeshBatch::JoinSettled(const GameObject& object, const glm::mat4& world, Pass pass, bool sorted, const Renderer& renderer)
	{
		if (!(pass == Shadows ? object.CastsOnlyMeshes() : object.DrawsOnlyMeshes()))
			return false;

		m_found.clear();

		for (Mesh* mesh : object.GetMeshes())
		{
			Joining joining{ mesh, 0, 0, 0, 0 };

			if (!std::as_const(*mesh).Settled(renderer, joining.materialValues, joining.meshValues))
				return false;

			const Material& material = **std::as_const(mesh->material);
			const Shader& shader = *material.shader;

			if (pass == Shadows)
			{
				// As Light::DrawCasters leaves out.
				if (!*material.shadows || !shader.shadow_id)
					continue;

				joining.program = shader.shadow_id;
				joining.instanced = shader.shadow_instanced_id;
			}
			else
			{
				if (sorted && shader.settings.transparency)
					return false;

				joining.program = shader.id;
				joining.instanced = shader.instanced_id;
			};

			if (!joining.instanced)
				return false;

			m_found.push_back(joining);
		};

		for (const Joining& joining : m_found)
			Join(joining, world, m_spare);

		return true;
	};

	void MeshBatch::Take(MeshBatch& piece)
	{
		for (Lot& taken : piece.m_lots)
		{
			Lot& lot = LotFor({ taken.first, taken.program, taken.instanced, taken.materialValues, taken.meshValues }, taken.mirrored, taken.key, spare);

			lot.instances.insert(lot.instances.end(), taken.instances.begin(), taken.instances.end());
			lot.count += taken.count;

			taken.instances.clear();
			piece.m_spare.push_back(std::move(taken.instances));
		};

		piece.m_lots.clear();
		piece.m_byKey.clear();
	};

	void MeshBatch::Join(Lot& lot, const Mesh& mesh, const glm::mat4& world)
	{
		const size_t before = lot.instances.size();

		lot.instances.resize(before + Renderer::FloatsPerInstance);

		float* const instance = lot.instances.data() + before;

		std::copy_n(glm::value_ptr(world), MODEL_FLOATS, instance);
		std::copy_n(glm::value_ptr(*std::as_const(mesh.material->color)), COLOR_FLOATS, instance + MODEL_FLOATS);
		instance[MODEL_FLOATS + COLOR_FLOATS] = Seed(*mesh.m_gameObject);

		lot.count++;
	};

	bool MeshBatch::Alike(const Lot& lot, const Mesh& mesh, uint32_t program, bool mirrored, uint64_t materialValues, uint64_t meshValues)
	{
		const Mesh& first = *lot.first;
		const Material& a = **first.material;
		const Material& b = **mesh.material;

		// All Material::Apply sets but the colour, which each instance has its own of, and the faces Mesh::Ready culls.
		// The variables by their hashes, since comparing them value by value for every mesh costs more than drawing it.
		const bool materials = &a == &b || (*a.shadows == *b.shadows && *a.sampling == *b.sampling && lot.materialValues == materialValues && *a.sides == *b.sides);

		return lot.program == program &&
			first.m_geometry == mesh.m_geometry &&
			*first.primitive_id == *mesh.primitive_id &&
			lot.mirrored == mirrored &&
			materials &&
			lot.meshValues == meshValues;
	};

	void MeshBatch::Draw(const Ready& ready)
	{
		Renderer* renderer = Renderer::Get();

		for (Lot& lot : m_lots)
		{
			Mesh& first = *lot.first;

			if (lot.count == 1)
			{
				ready(first, lot.program);
				first.Draw(lot.program, glm::make_mat4(lot.instances.data()));
			}
			else
			{
				ready(first, lot.instanced);
				renderer->DrawInstances(lot.instanced, *std::as_const(first.primitive_id), first.m_kept, lot.instances.data(), lot.count);
			};
		};

		// Last first, so the lots of a frame like this one take back the
		// instances they filled, already as large as they need.
		for (auto lot = m_lots.rbegin(); lot != m_lots.rend(); ++lot)
		{
			lot->instances.clear();
			spare.push_back(std::move(lot->instances));
		};

		m_lots.clear();
		m_byKey.clear();
	};

	#pragma endregion
};

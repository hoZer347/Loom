#include "FogOfWar.h"

#include "Engine.h"
#include "GameObject.h"
#include "Material.h"
#include "Mesh.h"
#include "Renderer.h"
#include "Scene.h"
#include "Shaders.h"
#include "UniformType.h"

#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstring>
#include <iostream>
#include <sstream>
#include <typeinfo>


namespace Loom
{
	namespace
	{
		// The smallest edge the fog is cut to, so a resolution of 0 cannot cut forever.
		constexpr float MIN_RESOLUTION = 0.001f;

		// The most times a triangle is halved, whatever its size.
		constexpr int MAX_DEPTH = 12;

		// The smallest soft edge, so no distance is divided by zero.
		constexpr float MIN_EDGE = 0.001f;

		// How much a resolution grows by while the fog has too many vertices.
		constexpr float COARSENING = 2.0f;

		// The fog sits this far in front of the surface it covers, so the two never fight over depth.
		constexpr float BIAS_SLOPE = -1.0f;
		constexpr float BIAS_CONSTANT = -2.0f;
		constexpr float BIAS_CLAMP = 0.0f;

		constexpr size_t POSITION_FLOATS = 3;
		constexpr size_t TRIANGLE_CORNERS = 3;
		constexpr size_t MATRIX_FLOATS = 16;
		constexpr char REVEALS_WORD[] = "reveals";

		// Runs once for each fog vertex: the most it has ever been inside a
		// range, carried over from the margin it was last written with.
		constexpr char PASS_CODE[] = R"(
uniform mat4 u_model;
uniform float u_margin;
uniform float u_marginBefore;

uvec4 VertexPass(vec3 position, uvec4 words)
{
	float now = Inside((u_model * vec4(position, 1.0)).xz, -u_margin) + u_margin;
	float before = uintBitsToFloat(words.x);
	float explored = before > 0.0 ? max(before - u_marginBefore + u_margin, 0.0) : 0.0;

	return uvec4(floatBitsToUint(max(explored, now)), 0u, 0u, 0u);
}
)";

		std::string PassSource()
		{
			return FogOfWarGrid::ShaderCode() + PASS_CODE;
		};

		void SetGrid(Renderer& renderer, uint32_t program, const FogOfWarGrid& grid, uint32_t texture)
		{
			const glm::vec2 cells = glm::vec2(grid.cells);

			renderer.SetUniform(program, "u_gridOrigin", UniformType::Vec2, glm::value_ptr(grid.origin));
			renderer.SetUniform(program, "u_cellSize", grid.cellSize);
			renderer.SetUniform(program, "u_gridCells", UniformType::Vec2, glm::value_ptr(cells));
			renderer.SetUniform(program, "u_recordsStart", (float)grid.recordsStart);
			renderer.SetTexture(program, "u_agents", texture);
		};

		std::string Trimmed(const std::string& text)
		{
			const auto space = [](unsigned char c) { return std::isspace(c) != 0; };

			const auto first = std::find_if_not(text.begin(), text.end(), space);
			const auto last = std::find_if_not(text.rbegin(), text.rend(), space).base();

			return first < last ? std::string(first, last) : std::string();
		};

		bool SameLetters(const std::string& a, const char* b)
		{
			return a.size() == std::strlen(b) && std::equal(a.begin(), a.end(), b, [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); });
		};

		void CollectMeshes(GameObject& object, std::vector<Mesh*>& meshes)
		{
			if (object.IsDisabled() || object.GetComponent<FogOfWarAgent>() != nullptr)
				return;

			// By type name, as GetComponent matches, since a script library's Mesh has its own type info.
			for (ComponentBase* component : object.GetComponents())
				if (strcmp(component->GetTypeName(), typeid(Mesh).name()) == 0)
					meshes.push_back((Mesh*)component);

			for (GameObject* child : object.GetChildren())
				CollectMeshes(*child, meshes);
		};

		// Whether the object and every GameObject above it are enabled.
		bool Enabled(const GameObject* object)
		{
			for (; object != nullptr; object = object->GetParent())
				if (object->IsDisabled())
					return false;

			return true;
		};

		bool Under(const GameObject* object, const Scene& scene)
		{
			for (; object != nullptr; object = object->GetParent())
				if (object == &scene.GetRoot())
					return true;

			return false;
		};

		bool Drawn(const Mesh& mesh)
		{
			return *std::as_const(mesh.primitive_id) == Mesh::Triangles;
		};

		float LongestEdge(const glm::vec3* triangle)
		{
			return std::max({ glm::distance(triangle[0], triangle[1]), glm::distance(triangle[1], triangle[2]), glm::distance(triangle[2], triangle[0]) });
		};

		// How many times a triangle is halved, in every edge, to leave none longer than the resolution.
		int DepthFor(const glm::vec3* triangle, float resolution)
		{
			float longest = LongestEdge(triangle);
			int depth = 0;

			while (longest > resolution && depth < MAX_DEPTH)
			{
				longest *= 0.5f;
				depth++;
			};

			return depth;
		};

		// Vertices the triangles make cut to the resolution, which stops counting past the most.
		uint64_t CutVertices(const std::vector<glm::vec3>& triangles, float resolution)
		{
			uint64_t total = 0;

			for (size_t i = 0; i + 2 < triangles.size(); i += 3)
			{
				total += (uint64_t)3 << (2 * DepthFor(&triangles[i], resolution));

				if (total > FogOfWarHost::MaxVertices)
					return total;
			};

			return total;
		};

		void Subdivide(glm::vec3 a, glm::vec3 b, glm::vec3 c, int depth, std::vector<float>& out)
		{
			if (depth == 0)
			{
				for (const glm::vec3& corner : { a, b, c })
				{
					out.insert(out.end(), { corner.x, corner.y, corner.z });
					out.insert(out.end(), FogOfWarHost::StateWords, 0.0f);
				};

				return;
			};

			const glm::vec3 ab = (a + b) * 0.5f;
			const glm::vec3 bc = (b + c) * 0.5f;
			const glm::vec3 ca = (c + a) * 0.5f;

			Subdivide(a, ab, ca, depth - 1, out);
			Subdivide(ab, b, bc, depth - 1, out);
			Subdivide(ca, bc, c, depth - 1, out);
			Subdivide(ab, bc, ca, depth - 1, out);
		};
	};

	#pragma region Lifetime

	FogOfWarHost::FogOfWarHost()
	{
		std::scoped_lock lock{ s_mutex };
		s_all.push_back(this);
	};

	FogOfWarHost::~FogOfWarHost()
	{
		std::scoped_lock lock{ s_mutex };

		Release();
		std::erase(s_all, this);
	};

	void FogOfWarHost::OnDetach()
	{
		std::scoped_lock lock{ s_mutex };
		Release();
	};

	void FogOfWarHost::Release()
	{
		Renderer* renderer = Renderer::Get();

		if (renderer)
		{
			if (m_kept)
				renderer->DestroyVertices(m_kept);

			if (m_pass)
				renderer->DeleteVertexPass(m_pass);

			if (m_texture)
				renderer->DestroyTexture(m_texture);
		};

		m_kept = 0;
		m_pass = 0;
		m_texture = 0;
		m_vertexCount = 0;
		m_builtResolution = 0.0f;
		m_signature.clear();
		m_gridHanded = { };
		m_stateStale = true;
		m_rebuild = true;
	};

	void FogOfWarHost::ReleaseAll()
	{
		std::scoped_lock lock{ s_mutex };

		for (FogOfWarHost* host : s_all)
			host->Release();
	};

	#pragma endregion

	#pragma region Teams

	const std::vector<FogOfWarHost::Team>& FogOfWarHost::Parsed() const
	{
		const unsigned long long version = VersionOf(&teams);

		if (m_parsedOnce && version == m_parsedVersion)
			return m_parsed;

		m_parsed.clear();
		m_parsedVersion = version;
		m_parsedOnce = true;

		std::istringstream lines(*std::as_const(teams));

		for (std::string line; std::getline(lines, line);)
		{
			line = Trimmed(line);

			Team team;
			const size_t word = line.find_last_of(" \t");

			if (word != std::string::npos && SameLetters(line.substr(word + 1), REVEALS_WORD))
			{
				team.reveals = true;
				line = Trimmed(line.substr(0, word));
			};

			if (line.empty())
				continue;

			team.name = line;
			m_parsed.push_back(team);
		};

		return m_parsed;
	};

	bool FogOfWarHost::Lists(const std::string& team) const
	{
		const std::vector<Team>& parsed = Parsed();

		return std::any_of(parsed.begin(), parsed.end(), [&team](const Team& listed) { return listed.name == team; });
	};

	bool FogOfWarHost::Reveals(const std::string& team) const
	{
		const std::vector<Team>& parsed = Parsed();
		const auto found = std::find_if(parsed.begin(), parsed.end(), [&team](const Team& listed) { return listed.name == team; });

		return found != parsed.end() && found->reveals;
	};

	std::vector<std::string> FogOfWarHost::TeamNames() const
	{
		std::vector<std::string> names;

		for (const Team& team : Parsed())
			names.push_back(team.name);

		return names;
	};

	std::vector<std::string> FogOfWarHost::AllTeamNames()
	{
		std::scoped_lock lock{ s_mutex };
		std::vector<std::string> names;

		for (const FogOfWarHost* host : s_all)
			for (const std::string& name : host->TeamNames())
				if (std::ranges::find(names, name) == names.end())
					names.push_back(name);

		return names;
	};

	bool FogOfWarHost::TeamReveals(const std::string& team)
	{
		std::scoped_lock lock{ s_mutex };

		return std::any_of(s_all.begin(), s_all.end(), [&team](const FogOfWarHost* host) { return host->Reveals(team); });
	};

	#pragma endregion

	#pragma region Building

	std::vector<unsigned long long> FogOfWarHost::Signature(float builtResolution) const
	{
		std::vector<Mesh*> meshes;
		CollectMeshes(*m_gameObject, meshes);

		const glm::mat4 toHost = glm::inverse(m_gameObject->WorldMatrix());
		std::vector<unsigned long long> signature{ std::bit_cast<uint32_t>(builtResolution) };

		for (Mesh* mesh : meshes)
		{
			signature.push_back((unsigned long long)(uintptr_t)mesh);

			if (!Drawn(*mesh))
			{
				signature.push_back(0);
				continue;
			};

			signature.push_back(mesh->VersionOf(&mesh->m_vertices));

			const glm::mat4 toHostSpace = toHost * mesh->GetGameObject()->WorldMatrix();
			const float* matrix = glm::value_ptr(toHostSpace);

			for (size_t i = 0; i < MATRIX_FLOATS; i++)
				signature.push_back(std::bit_cast<uint32_t>(matrix[i]));

			// Indices carry no version, so they are held by value.
			signature.push_back(mesh->m_indices.size());
			signature.insert(signature.end(), mesh->m_indices.begin(), mesh->m_indices.end());
		};

		return signature;
	};

	void FogOfWarHost::Refresh()
	{
		Renderer* renderer = Renderer::Get();

		if (!renderer || m_failed || m_gameObject == nullptr)
			return;

		const float wanted = std::max(*std::as_const(resolution), MIN_RESOLUTION);
		const std::vector<unsigned long long> signature = Signature(wanted);

		if (!m_rebuild && m_kept && signature == m_signature)
			return;

		m_rebuild = false;
		m_signature = signature;

		std::vector<Mesh*> meshes;
		CollectMeshes(*m_gameObject, meshes);

		const glm::mat4 toHost = glm::inverse(m_gameObject->WorldMatrix());
		std::vector<glm::vec3> triangles;

		for (Mesh* mesh : meshes)
		{
			if (!Drawn(*mesh))
				continue;

			const glm::mat4 toHostSpace = toHost * mesh->GetGameObject()->WorldMatrix();
			const std::vector<float>& vertices = *std::as_const(mesh->m_vertices);
			const std::vector<uint32_t>& indices = mesh->m_indices;

			const size_t available = vertices.size() / POSITION_FLOATS;
			const size_t corners = indices.empty() ? available : indices.size();

			// The corners in drawing order, through the indices when there are any; a triangle reaching past the vertices is left out.
			for (size_t corner = 0; corner + TRIANGLE_CORNERS <= corners; corner += TRIANGLE_CORNERS)
			{
				const auto vertexAt = [&indices, corner](size_t offset) { return indices.empty() ? corner + offset : (size_t)indices[corner + offset]; };

				if (vertexAt(0) >= available || vertexAt(1) >= available || vertexAt(2) >= available)
					continue;

				for (size_t offset = 0; offset < TRIANGLE_CORNERS; offset++)
				{
					const size_t i = vertexAt(offset) * POSITION_FLOATS;
					triangles.push_back(glm::vec3(toHostSpace * glm::vec4(vertices[i], vertices[i + 1], vertices[i + 2], 1.0f)));
				};
			};
		};

		float built = wanted;
		bool coarsened = false;

		// Past the vertex cap the cut gets coarser until it fits, or until no triangle is cut at all.
		for (uint64_t cut = CutVertices(triangles, built); cut > MaxVertices && cut != triangles.size(); cut = CutVertices(triangles, built))
		{
			if (!coarsened)
				std::cerr << "FogOfWarHost: a resolution of " << wanted << " would make more than " << MaxVertices << " vertices, so the fog is cut coarser" << std::endl;

			coarsened = true;
			built *= COARSENING;
		};

		if (triangles.size() > MaxVertices)
			triangles.resize(MaxVertices - MaxVertices % 3);

		std::vector<float> data;
		data.reserve(triangles.size() * (POSITION_FLOATS + StateWords));

		for (size_t i = 0; i + 2 < triangles.size(); i += 3)
			Subdivide(triangles[i], triangles[i + 1], triangles[i + 2], DepthFor(&triangles[i], built), data);

		m_vertexCount = (uint32_t)(data.size() / (POSITION_FLOATS + StateWords));
		m_builtResolution = built;

		if (!m_pass)
		{
			try
			{
				m_pass = renderer->CreateVertexPass("FogOfWar", PassSource());
			}
			catch (const std::exception& e)
			{
				std::cerr << "FogOfWarHost: the vertex pass does not compile: " << e.what() << std::endl;
				m_failed = true;
				return;
			};
		};

		if (!m_texture)
			m_texture = renderer->CreateDataTexture();

		if (!m_kept)
			m_kept = renderer->CreateVertices();

		VertexLayout layout(VertexFormat::Position);
		layout.layers.push_back({ StateLayer, StateWords });

		renderer->SetVertices(m_kept, data.data(), m_vertexCount, Mesh::Static, layout);

		m_gridHanded = { };
		m_stateStale = true;
	};

	#pragma endregion

	#pragma region Frame

	bool FogOfWarHost::In(const Scene& scene) const
	{
		for (const GameObject* object = m_gameObject; object != nullptr; object = object->GetParent())
			if (object == &scene.GetRoot())
				return true;

		return false;
	};

	bool FogOfWarHost::Active() const
	{
		for (const GameObject* object = m_gameObject; object != nullptr; object = object->GetParent())
			if (object->IsDisabled())
				return false;

		return m_gameObject != nullptr;
	};

	void FogOfWarHost::Prepare(Scene& scene)
	{
		std::scoped_lock lock{ s_mutex };

		if (!Engine::updateScenes || s_all.empty())
		{
			for (FogOfWarAgent* agent : FogOfWarAgent::s_all)
				agent->Hide(false);

			return;
		};

		// Only the agents of this scene count, and only while they and what they stand under are enabled.
		std::vector<FogOfWarAgent*> sighted;

		for (FogOfWarAgent* agent : FogOfWarAgent::s_all)
		{
			if (!Under(agent->m_gameObject, scene))
				continue;

			if (Enabled(agent->m_gameObject))
				sighted.push_back(agent);
			else agent->Hide(false);
		};

		std::vector<Revealer> revealers;

		for (const FogOfWarAgent* agent : sighted)
			if (TeamReveals(agent->team))
				revealers.push_back({ agent->Ground(), (*std::as_const(agent->range)).Value() });

		float margin = 0.0f;

		for (FogOfWarHost* host : s_all)
			if (host->In(scene) && host->Active())
			{
				host->Refresh();
				margin = std::max(margin, host->Margin());
			}

		const FogOfWarGrid grid = FogOfWarGrid::Build(revealers, margin);

		for (FogOfWarAgent* agent : sighted)
			agent->Hide(!TeamReveals(agent->team) && !grid.Reveals(agent->Ground()));

		for (FogOfWarHost* host : s_all)
			if (host->In(scene) && host->Active())
				host->Update(grid);
	};

	float FogOfWarHost::Margin() const
	{
		if (m_gameObject == nullptr)
			return 0.0f;

		const glm::mat4 model = m_gameObject->WorldMatrix();
		const float scale = std::max({ glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])), glm::length(glm::vec3(model[2])) });

		return m_builtResolution * scale;
	};

	void FogOfWarHost::Update(const FogOfWarGrid& grid)
	{
		Renderer* renderer = Renderer::Get();

		if (!renderer || m_failed || !m_kept || !m_pass || !m_texture || m_vertexCount == 0)
			return;

		const glm::mat4 model = m_gameObject->WorldMatrix();
		const float margin = Margin();

		if (!m_stateStale && grid == m_gridHanded && model == m_modelHanded && margin == m_marginHanded)
			return;

		if (m_stateStale || grid.texels != m_gridHanded.texels)
			renderer->SetDataTexture(m_texture, FogOfWarGrid::DataWidth, grid.Height(), grid.texels.data());

		SetGrid(*renderer, m_pass, grid, m_texture);
		renderer->SetUniform(m_pass, "u_model", model);
		renderer->SetUniform(m_pass, "u_margin", margin);
		renderer->SetUniform(m_pass, "u_marginBefore", m_marginHanded);
		renderer->RunVertexPass(m_pass, m_kept, StateLayer);

		m_gridHanded = grid;
		m_modelHanded = model;
		m_marginHanded = margin;
		m_stateStale = false;
	};

	void FogOfWarHost::DrawAll(Scene& scene)
	{
		if (!Engine::updateScenes)
			return;

		std::scoped_lock lock{ s_mutex };

		for (FogOfWarHost* host : s_all)
			if (host->In(scene) && host->Active())
				host->Draw();
	};

	void FogOfWarHost::Draw()
	{
		Renderer* renderer = Renderer::Get();

		if (!renderer || m_failed || !m_kept || !m_texture || m_vertexCount == 0)
			return;

		Shader* shader = Material::SharedShader(ShaderPath);

		if (shader == nullptr || !shader->id)
		{
			static bool warned = false;

			if (!warned)
			{
				warned = true;
				std::cerr << "FogOfWarHost: " << ShaderPath << " does not compile: " << Shader::lastError << std::endl;
			};

			return;
		};

		const uint32_t program = shader->id;

		SetGrid(*renderer, program, m_gridHanded, m_texture);
		renderer->SetUniform(program, "u_model", m_gameObject->WorldMatrix());
		renderer->SetUniform(program, "u_exploredOpacity", *std::as_const(exploredOpacity));
		renderer->SetUniform(program, "u_margin", m_marginHanded);
		renderer->SetUniform(program, "u_edge", std::max(*std::as_const(edge), MIN_EDGE));
		Scene::ApplyView(program);

		renderer->SetCullFace(CullFace::None);
		renderer->SetDepthTestEqual(true);
		renderer->SetDepthBias(BIAS_SLOPE, BIAS_CONSTANT, BIAS_CLAMP);

		renderer->DrawVertices(program, Mesh::Triangles, m_kept);

		renderer->SetDepthBias(0.0f, 0.0f, 0.0f);
		renderer->SetDepthTestEqual(false);
	};

	#pragma endregion
};

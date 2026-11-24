#include "doctest.h"

#include "Render Support.h"
#include "Test Support.h"

#include "Camera.h"
#include "ComponentRegistry.h"
#include "Engine.h"
#include "FogOfWar.h"
#include "GameObject.h"
#include "Material.h"
#include "Mesh.h"
#include "Scene.h"
#include "SceneSerializer.h"
#include "Shaders.h"

#include "glm/glm.hpp"
#include "glm/gtc/constants.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using LoomTests::Pump;
using LoomTests::RecordingRenderer;


#pragma region Helpers

namespace
{
	constexpr size_t POSITION_FLOATS = 3;
	constexpr size_t FOG_VERTEX_FLOATS = POSITION_FLOATS + Loom::FogOfWarHost::StateWords;

	// A square of ground on the XZ plane, side long and centred on its origin, as two triangles.
	std::vector<float> Ground(float side)
	{
		const float h = side * 0.5f;

		return
		{
			-h, 0.0f, -h,  -h, 0.0f, h,  h, 0.0f, h,
			-h, 0.0f, -h,   h, 0.0f, h,  h, 0.0f, -h,
		};
	};

	// Puts Engine::updateScenes back once a case that sets it is done.
	struct Playing
	{
		explicit Playing(bool playing) : m_previous(Loom::Engine::updateScenes) { Loom::Engine::updateScenes = playing; };
		~Playing() { Loom::Engine::updateScenes = m_previous; };

	private:
		bool m_previous;
	};

	// Counts how often it is drawn.
	struct DrawWitness final : Loom::Component<DrawWitness>
	{
		void OnRender() override { draws++; };

		int draws = 0;
	};

	// Doubles what it is applied to.
	struct Doubled final : Loom::TypedModifier<float>
	{
		void Apply(float& value) const override { value *= 2.0f; };
	};

	Loom::FogOfWarAgent* AgentAt(Loom::Scene& scene, const std::string& team, const glm::vec3& position, float range)
	{
		Loom::GameObject* holder = scene.AddChild(team);
		Pump();

		Loom::FogOfWarAgent* agent = holder->Attach<Loom::FogOfWarAgent>();
		agent->team = team;
		agent->range->SetBase(range);
		holder->transform.position = position;
		Pump();

		return agent;
	};

	// The kept vertices the host's pass last ran on.
	const RecordingRenderer::Kept& FogVertices(const RecordingRenderer& renderer)
	{
		REQUIRE(!renderer.passRuns.empty());
		return renderer.kept.at(renderer.passRuns.back().vertices);
	};
};

#pragma endregion


TEST_SUITE("FogOfWar")
{
	#pragma region Grid

	TEST_CASE("the grid reveals exactly the points within range of a revealer")
	{
		constexpr unsigned SEED = 7;
		constexpr int REVEALERS = 40;
		constexpr int SAMPLES = 4000;
		constexpr float SPREAD = 60.0f;
		constexpr float MAX_RANGE = 6.0f;
		constexpr float MARGIN = 10.0f;

		std::mt19937 random(SEED);
		std::uniform_real_distribution<float> place(-SPREAD, SPREAD);
		std::uniform_real_distribution<float> reach(0.0f, MAX_RANGE);

		std::vector<Loom::Revealer> revealers;

		for (int i = 0; i < REVEALERS; i++)
			revealers.push_back({ glm::vec2(place(random), place(random)), reach(random) });

		const Loom::FogOfWarGrid grid = Loom::FogOfWarGrid::Build(revealers);

		CHECK(grid.cells.x <= Loom::FogOfWarGrid::MaxCellsAcross);
		CHECK(grid.cells.y <= Loom::FogOfWarGrid::MaxCellsAcross);
		CHECK(grid.texels.size() % (Loom::FogOfWarGrid::DataWidth * RecordingRenderer::TEXEL_FLOATS) == 0);

		std::uniform_real_distribution<float> sample(-SPREAD - MARGIN, SPREAD + MARGIN);

		for (int i = 0; i < SAMPLES; i++)
		{
			const glm::vec2 point(sample(random), sample(random));
			const bool expected = std::any_of(
				revealers.begin(),
				revealers.end(),
				[&point](const Loom::Revealer& revealer) { return glm::distance(point, revealer.position) < revealer.range; });

			CHECK(grid.Reveals(point) == expected);
		};
	};

	TEST_CASE("a grid of nothing, or of revealers with no range, is one zero row that reveals nothing")
	{
		const std::vector<Loom::Revealer> none{ { glm::vec2(1.0f), 0.0f }, { glm::vec2(-1.0f), -2.0f } };

		for (const Loom::FogOfWarGrid& grid : { Loom::FogOfWarGrid::Build({ }), Loom::FogOfWarGrid::Build(none) })
		{
			CHECK(grid.cells == glm::ivec2(0));
			CHECK(grid.Height() == 1);
			CHECK(std::all_of(grid.texels.begin(), grid.texels.end(), [](float f) { return f == 0.0f; }));
			CHECK_FALSE(grid.Reveals(glm::vec2(1.0f)));
		};
	};

	TEST_CASE("a grid is the same for the same revealers")
	{
		const std::vector<Loom::Revealer> revealers{ { glm::vec2(2.0f, 3.0f), 4.0f } };

		CHECK(Loom::FogOfWarGrid::Build(revealers) == Loom::FogOfWarGrid::Build(revealers));
	};

	#pragma endregion

	#pragma region Teams

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "player and ally reveal, neutral, enemy and unknown teams do not")
	{
		Loom::Scene scene("teams");
		Pump();

		Loom::FogOfWarHost* host = scene.AddChild("Ground")->Attach<Loom::FogOfWarHost>();
		Pump();

		CHECK(host->TeamNames() == std::vector<std::string>{ "Player", "Ally", "Neutral", "Enemy" });
		CHECK(Loom::FogOfWarHost::TeamReveals("Player"));
		CHECK(Loom::FogOfWarHost::TeamReveals("Ally"));
		CHECK_FALSE(Loom::FogOfWarHost::TeamReveals("Neutral"));
		CHECK_FALSE(Loom::FogOfWarHost::TeamReveals("Enemy"));
		CHECK_FALSE(Loom::FogOfWarHost::TeamReveals("Pirates"));
		CHECK_FALSE(host->Lists("Pirates"));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a team added to the table reveals if it says so, and the agents can pick it")
	{
		Loom::Scene scene("more teams");
		Pump();

		Loom::FogOfWarHost* host = scene.AddChild("Ground")->Attach<Loom::FogOfWarHost>();
		Loom::FogOfWarAgent* agent = scene.AddChild("Scout")->Attach<Loom::FogOfWarAgent>();
		Pump();

		host->teams = Loom::MultilineText("Player reveals\nScouts Reveals\nBandits");
		Pump();

		CHECK(Loom::FogOfWarHost::TeamReveals("Scouts"));
		CHECK_FALSE(Loom::FogOfWarHost::TeamReveals("Bandits"));
		CHECK_FALSE(Loom::FogOfWarHost::TeamReveals("Ally"));

		const Loom::SerializedField* teamField = nullptr;

		for (const Loom::SerializedField& field : agent->GetFields())
			if (field.data == &*std::as_const(agent->team))
				teamField = &field;

		REQUIRE(teamField != nullptr);
		CHECK(agent->GetFieldChoices(*teamField) == std::vector<std::string>{ "Player", "Scouts", "Bandits" });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the host and agent are built-ins the editor adds by name")
	{
		Loom::Scene scene("by name");
		Pump();

		CHECK(Loom::ComponentRegistry::Create("FogOfWarHost", scene.GetRoot()) != nullptr);
		CHECK(Loom::ComponentRegistry::Create("FogOfWarAgent", *scene.AddChild("Agent")) != nullptr);
		Pump();
	};

	#pragma endregion

	#pragma region Hiding

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "in play an agent that does not reveal is hidden unless a revealing one is in range")
	{
		const Playing playing(true);

		Loom::Scene scene("hiding");
		Pump();

		scene.AddChild("Ground")->Attach<Loom::FogOfWarHost>();
		Pump();

		Loom::FogOfWarAgent* player = AgentAt(scene, "Player", glm::vec3(0.0f), 5.0f);
		Loom::FogOfWarAgent* near = AgentAt(scene, "Enemy", glm::vec3(3.0f, 0.0f, 0.0f), 1.0f);
		Loom::FogOfWarAgent* far = AgentAt(scene, "Enemy", glm::vec3(20.0f, 0.0f, 0.0f), 1.0f);
		Loom::FogOfWarAgent* neutral = AgentAt(scene, "Neutral", glm::vec3(-20.0f, 0.0f, 0.0f), 1.0f);
		Loom::FogOfWarAgent* ally = AgentAt(scene, "Ally", glm::vec3(0.0f, 0.0f, 40.0f), 1.0f);

		Loom::FogOfWarHost::Prepare(scene);

		CHECK_FALSE(player->IsHiding());
		CHECK_FALSE(near->IsHiding());
		CHECK(far->IsHiding());
		CHECK(neutral->IsHiding());
		CHECK_FALSE(ally->IsHiding());
		CHECK(far->GetGameObject()->IsHidden());

		// Height does not count: distance is along the ground.
		player->GetGameObject()->transform.position = glm::vec3(20.0f, 50.0f, 0.0f);
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		CHECK(near->IsHiding());
		CHECK_FALSE(far->IsHiding());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "out of play every agent shows")
	{
		Loom::Scene scene("editing");
		Pump();

		scene.AddChild("Ground")->Attach<Loom::FogOfWarHost>();
		Pump();

		Loom::FogOfWarAgent* enemy = AgentAt(scene, "Enemy", glm::vec3(0.0f), 1.0f);

		{
			const Playing playing(true);
			Loom::FogOfWarHost::Prepare(scene);
			CHECK(enemy->IsHiding());
		};

		const Playing editing(false);
		Loom::FogOfWarHost::Prepare(scene);

		CHECK_FALSE(enemy->IsHiding());
		CHECK_FALSE(enemy->GetGameObject()->IsHidden());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a revealer's range is an attribute its modifiers change")
	{
		const Playing playing(true);

		Loom::Scene scene("attribute range");
		Pump();

		scene.AddChild("Ground")->Attach<Loom::FogOfWarHost>();
		Pump();

		Loom::FogOfWarAgent* player = AgentAt(scene, "Player", glm::vec3(0.0f), 4.0f);
		Loom::FogOfWarAgent* enemy = AgentAt(scene, "Enemy", glm::vec3(6.0f, 0.0f, 0.0f), 1.0f);

		Loom::FogOfWarHost::Prepare(scene);
		CHECK(enemy->IsHiding());

		player->range->AddModifier<Doubled>();
		Loom::FogOfWarHost::Prepare(scene);
		CHECK_FALSE(enemy->IsHiding());

		CHECK(player->range->Base() == doctest::Approx(4.0f));
		CHECK(player->range->Value() == doctest::Approx(8.0f));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a hidden object and what is under it are not drawn, and it still updates")
	{
		RecordingRenderer renderer;

		Loom::Scene scene("hidden");
		Pump();

		Loom::GameObject* parent = scene.AddChild("Parent");
		Pump();

		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		DrawWitness* witness = child->Attach<DrawWitness>();
		Pump();

		scene.Render();
		CHECK(witness->draws == 1);

		parent->SetHidden(true);
		scene.Render();
		CHECK(witness->draws == 1);

		parent->SetHidden(false);
		scene.Render();
		CHECK(witness->draws == 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "being hidden is not saved")
	{
		Loom::Scene scene("hidden save");
		Pump();

		Loom::GameObject* object = scene.AddChild("Object");
		Pump();

		const std::string shown = Loom::SceneSerializer::Serialize(scene);

		object->SetHidden(true);

		CHECK(Loom::SceneSerializer::Serialize(scene) == shown);
	};

	#pragma endregion

	#pragma region Fog Mesh

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the fog is cut from every mesh under the host, its own included, and leaves out agents and disabled objects")
	{
		const Playing playing(true);
		RecordingRenderer renderer;

		constexpr float SMALL = 0.5f;

		Loom::Scene scene("fog mesh");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		Loom::GameObject* rock = ground->AddChild("Rock");
		Loom::GameObject* unit = ground->AddChild("Unit");
		Loom::GameObject* off = ground->AddChild("Off");
		Pump();

		Loom::FogOfWarHost* host = ground->Attach<Loom::FogOfWarHost>();
		host->resolution = 1.0f;

		for (Loom::GameObject* holder : { ground, rock, unit, off })
			holder->Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = Ground(SMALL);

		unit->Attach<Loom::FogOfWarAgent>();
		off->SetDisabled(true);
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		// Two meshes, two triangles each, none cut.
		constexpr uint32_t EXPECTED = 2 * 2 * 3;

		CHECK(host->VertexCount() == EXPECTED);
		CHECK(FogVertices(renderer).vertices.size() == EXPECTED * FOG_VERTEX_FLOATS);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an indexed mesh is covered through its indices, and the fog is cut again when they change")
	{
		const Playing playing(true);
		RecordingRenderer renderer;

		constexpr float SMALL = 0.5f;
		constexpr uint32_t TRIANGLE_VERTICES = 3;

		Loom::Scene scene("fog indexed");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		const float h = SMALL * 0.5f;

		Loom::Mesh* mesh = ground->Attach<Loom::Mesh>(Loom::Mesh::Triangles);
		mesh->m_vertices = std::vector<float>{ -h, 0.0f, -h,  -h, 0.0f, h,  h, 0.0f, h,  h, 0.0f, -h };
		mesh->m_indices = { 0, 1, 2, 0, 2, 3 };

		Loom::FogOfWarHost* host = ground->Attach<Loom::FogOfWarHost>();
		host->resolution = 1.0f;
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		CHECK(host->VertexCount() == 2 * TRIANGLE_VERTICES);

		mesh->m_indices = { 0, 1, 2 };
		Loom::FogOfWarHost::Prepare(scene);

		CHECK(host->VertexCount() == TRIANGLE_VERTICES);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the fog is cut again when a mesh under the host moves against it")
	{
		const Playing playing(true);
		RecordingRenderer renderer;

		constexpr float SMALL = 0.5f;
		constexpr float SHIFT = 5.0f;

		Loom::Scene scene("fog moving");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		Loom::GameObject* door = ground->AddChild("Door");
		Pump();

		door->Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = Ground(SMALL);
		ground->Attach<Loom::FogOfWarHost>()->resolution = 1.0f;
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		const float before = FogVertices(renderer).vertices.front();

		door->transform.position = glm::vec3(SHIFT, 0.0f, 0.0f);
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		CHECK(FogVertices(renderer).vertices.front() == doctest::Approx(before + SHIFT));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "no edge of the fog is longer than its resolution, and its state starts dark")
	{
		const Playing playing(true);
		RecordingRenderer renderer;

		constexpr float SIDE = 10.0f;
		constexpr float RESOLUTION = 1.5f;

		Loom::Scene scene("fog cut");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		ground->transform.position = glm::vec3(100.0f, 0.0f, 0.0f);
		ground->Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = Ground(SIDE);

		Loom::FogOfWarHost* host = ground->Attach<Loom::FogOfWarHost>();
		host->resolution = RESOLUTION;
		Pump();

		Loom::FogOfWarHost::Prepare(scene);

		const std::vector<float>& vertices = FogVertices(renderer).vertices;
		const size_t count = vertices.size() / FOG_VERTEX_FLOATS;

		REQUIRE(count == host->VertexCount());
		REQUIRE(count > 6);
		CHECK(host->BuiltResolution() == doctest::Approx(RESOLUTION));

		constexpr size_t CORNERS = 3;
		float area = 0.0f;

		for (size_t triangle = 0; triangle + CORNERS <= count; triangle += CORNERS)
		{
			glm::vec3 corners[CORNERS];

			for (size_t i = 0; i < CORNERS; i++)
			{
				const float* vertex = vertices.data() + (triangle + i) * FOG_VERTEX_FLOATS;

				corners[i] = glm::vec3(vertex[0], vertex[1], vertex[2]);
				CHECK(vertex[POSITION_FLOATS] == 0.0f);
			};

			for (size_t i = 0; i < CORNERS; i++)
				CHECK(glm::distance(corners[i], corners[(i + 1) % CORNERS]) <= RESOLUTION);

			area += 0.5f * glm::length(glm::cross(corners[1] - corners[0], corners[2] - corners[0]));
		};

		// In the host's own space, and all of the ground.
		CHECK(area == doctest::Approx(SIDE * SIDE));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the pass runs once on the state layer, again only when the revealers move")
	{
		const Playing playing(true);
		RecordingRenderer renderer;

		Loom::Scene scene("fog pass");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		ground->Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = Ground(4.0f);
		Loom::FogOfWarHost* host = ground->Attach<Loom::FogOfWarHost>();
		Pump();

		Loom::FogOfWarAgent* player = AgentAt(scene, "Player", glm::vec3(0.0f), 2.0f);

		Loom::FogOfWarHost::Prepare(scene);

		REQUIRE(renderer.passRuns.size() == 1);
		CHECK(renderer.passRuns[0].layer == Loom::FogOfWarHost::StateLayer);
		CHECK(renderer.passRuns[0].count == host->VertexCount());
		REQUIRE(renderer.dataTextures.size() == 1);

		const RecordingRenderer::DataTexture& data = renderer.dataTextures.begin()->second;

		CHECK(data.sets == 1);
		CHECK(data.width == Loom::FogOfWarGrid::DataWidth);

		Loom::FogOfWarHost::Prepare(scene);
		CHECK(renderer.passRuns.size() == 1);
		CHECK(data.sets == 1);

		player->GetGameObject()->transform.position = glm::vec3(1.0f, 0.0f, 0.0f);
		Pump();

		Loom::FogOfWarHost::Prepare(scene);
		CHECK(renderer.passRuns.size() == 2);
		CHECK(data.sets == 2);

		const float margin = *std::as_const(host->resolution);
		const Loom::FogOfWarGrid grid = Loom::FogOfWarGrid::Build(std::vector<Loom::Revealer>{ { glm::vec2(1.0f, 0.0f), 2.0f } }, margin);

		CHECK(renderer.floats.at("u_margin") == doctest::Approx(margin));
		CHECK(data.texels == grid.texels);
		CHECK(renderer.floats.at("u_cellSize") == doctest::Approx(grid.cellSize));
		CHECK(renderer.floats.at("u_recordsStart") == doctest::Approx((float)grid.recordsStart));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the fog draws on the ground's depth in play only, and gives its GPU state back when it goes")
	{
		RecordingRenderer renderer;

		Loom::Scene scene("fog draw");
		Pump();

		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		ground->Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = Ground(4.0f);
		ground->Attach<Loom::FogOfWarHost>();
		Pump();

		{
			const Playing editing(false);

			Loom::FogOfWarHost::Prepare(scene);
			Loom::FogOfWarHost::DrawAll(scene);

			CHECK(renderer.passRuns.empty());
			CHECK(renderer.depthTestsEqual.empty());
		};

		const Playing playing(true);

		Loom::FogOfWarHost::Prepare(scene);
		Loom::FogOfWarHost::DrawAll(scene);

		CHECK(renderer.depthTestsEqual == std::vector<bool>{ true, false });
		REQUIRE(!renderer.passRuns.empty());

		const uint32_t pass = renderer.passRuns.back().pass;

		ground->DetachComponent(ground->GetComponent<Loom::FogOfWarHost>());
		Pump();

		CHECK(std::find(renderer.deletedPasses.begin(), renderer.deletedPasses.end(), pass) != renderer.deletedPasses.end());
		CHECK(renderer.destroyedTextures.size() == 1);
	};

	#pragma endregion
};


#pragma region Rendering

#ifndef __EMSCRIPTEN__

namespace
{
	using LoomTests::Image;
	using LoomTests::RenderFixture;

	constexpr float FOG_GROUND_SIDE = 40.0f;
	constexpr float CAMERA_HEIGHT = 20.0f;
	constexpr glm::vec3 LOOK_DOWN(-90.0f, 0.0f, 0.0f);
	constexpr float REVEAL_RANGE = 3.0f;
	constexpr float UNIT_SIDE = 1.0f;
	constexpr float UNIT_HEIGHT = 0.5f;
	constexpr glm::vec3 FIRST_STOP(-6.0f, 0.0f, 0.0f);
	constexpr glm::vec3 SECOND_STOP(6.0f, 0.0f, 0.0f);
	constexpr glm::vec3 NEVER_SEEN(0.0f, 0.0f, -6.0f);
	constexpr glm::vec3 BESIDE(0.0f, 0.0f, 1.5f);

	const glm::u8vec3 BLACK(0, 0, 0);
	const glm::u8vec3 WHITE(255, 255, 255);
	const glm::u8vec3 RED(255, 0, 0);

	// What ground that has been explored may show, between dark and clear.
	constexpr int EXPLORED_LOWEST = 40;
	constexpr int EXPLORED_HIGHEST = 200;

	// Draws each mesh in its material's colour, unlit.
	constexpr char UNLIT[] = "Loom/Unlit.shader";

	struct VulkanFogFixture : RenderFixture
	{
		VulkanFogFixture() : RenderFixture(DEFAULT_SIZE, Loom::Backend::Vulkan) { };
	};

	glm::ivec2 PixelOf(const Loom::Camera& camera, const Image& image, const glm::vec3& world)
	{
		const glm::vec4 clip = camera.ViewProjection((float)image.width / image.height) * glm::vec4(world, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;

		return glm::ivec2((ndc.x + 1.0f) * 0.5f * image.width, (1.0f - ndc.y) * 0.5f * image.height);
	};

	// A flat square, side across, raised by height, in colour.
	void Flat(Loom::GameObject& holder, Loom::Shader& shader, float side, float height, const glm::vec3& colour)
	{
		Loom::Material* material = holder.Attach<Loom::Material>();
		material->shader = &shader;
		material->color = colour;

		std::vector<float> vertices = Ground(side);

		for (size_t i = 1; i < vertices.size(); i += POSITION_FLOATS)
			vertices[i] = height;

		holder.Attach<Loom::Mesh>(Loom::Mesh::Triangles)->m_vertices = vertices;
	};

	// White ground under fog. A player stops at FIRST_STOP, then at
	// SECOND_STOP, with an enemy beside each: one in ground explored, one in
	// ground revealed, and NEVER_SEEN unrevealed.
	void ThreeStates(RenderFixture& fixture, const std::string& name)
	{
		const Playing playing(true);

		Loom::Shader& shader = *Loom::Material::SharedShader(UNLIT);

		Loom::Scene scene(name);
		Pump();

		Loom::GameObject* eye = scene.AddChild("Camera");
		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		Loom::Camera* camera = eye->Attach<Loom::Camera>();
		eye->transform.position = glm::vec3(0.0f, CAMERA_HEIGHT, 0.0f);
		eye->transform.rotation = LOOK_DOWN;

		Flat(*ground, shader, FOG_GROUND_SIDE, 0.0f, glm::vec3(1.0f));
		ground->Attach<Loom::FogOfWarHost>();
		Pump();

		Loom::FogOfWarAgent* player = AgentAt(scene, "Player", FIRST_STOP, REVEAL_RANGE);
		Loom::FogOfWarAgent* explored = AgentAt(scene, "Enemy", FIRST_STOP + BESIDE, 0.0f);
		Loom::FogOfWarAgent* revealed = AgentAt(scene, "Enemy", SECOND_STOP + BESIDE, 0.0f);

		for (Loom::FogOfWarAgent* enemy : { explored, revealed })
			Flat(*enemy->GetGameObject(), shader, UNIT_SIDE, UNIT_HEIGHT, glm::vec3(1.0f, 0.0f, 0.0f));

		Pump();

		fixture.Frame();

		player->GetGameObject()->transform.position = SECOND_STOP;
		Pump();

		const Image image = fixture.Frame();

		image.Save(name);

		const auto at = [&image, camera](const glm::vec3& world)
		{
			const glm::ivec2 pixel = PixelOf(*camera, image, world);
			return image.At(pixel.x, pixel.y);
		};

		CHECK(at(NEVER_SEEN) == BLACK);
		CHECK(at(SECOND_STOP) == WHITE);
		CHECK(at(SECOND_STOP + BESIDE) == RED);

		// Explored ground shows dimmed, and the enemy there is hidden.
		for (const glm::vec3& point : { FIRST_STOP, FIRST_STOP + BESIDE })
		{
			const glm::u8vec3 colour = at(point);

			CHECK(colour.r == colour.g);
			CHECK(colour.g == colour.b);
			CHECK((int)colour.r > EXPLORED_LOWEST);
			CHECK((int)colour.r < EXPLORED_HIGHEST);
		};

		CHECK(explored->IsHiding());
		CHECK_FALSE(revealed->IsHiding());
	};

	// Fine enough that the ring's samples are pixels apart.
	constexpr glm::ivec2 FINE_SIZE{ 640, 360 };

	// Triangles far longer than the fog's soft edge, around a player between their corners.
	constexpr float COARSE_RESOLUTION = 2.0f;
	constexpr float SHARP_EDGE = 0.25f;
	constexpr glm::vec3 OFF_CORNER(0.6f, 0.0f, 0.35f);

	// How far either side of the soft edge the ground is checked.
	constexpr float RING_SLACK = 0.1f;
	constexpr int RING_SAMPLES = 48;
	constexpr int CLEAR_LOWEST = 230;
	constexpr int DARK_HIGHEST = 25;

	// Fog cut coarser than its soft edge, round one player: whatever the
	// angle, the ground just inside the range is clear and just outside dark.
	void SmoothRing(RenderFixture& fixture, const std::string& name)
	{
		const Playing playing(true);

		Loom::Shader& shader = *Loom::Material::SharedShader(UNLIT);

		Loom::Scene scene(name);
		Pump();

		Loom::GameObject* eye = scene.AddChild("Camera");
		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		Loom::Camera* camera = eye->Attach<Loom::Camera>();
		eye->transform.position = glm::vec3(0.0f, CAMERA_HEIGHT, 0.0f);
		eye->transform.rotation = LOOK_DOWN;

		Flat(*ground, shader, FOG_GROUND_SIDE, 0.0f, glm::vec3(1.0f));

		Loom::FogOfWarHost* host = ground->Attach<Loom::FogOfWarHost>();
		host->resolution = COARSE_RESOLUTION;
		host->edge = SHARP_EDGE;
		Pump();

		AgentAt(scene, "Player", OFF_CORNER, REVEAL_RANGE);

		fixture.Frame();

		const Image image = fixture.Frame();

		image.Save(name);

		for (int i = 0; i < RING_SAMPLES; i++)
		{
			const float angle = glm::two_pi<float>() * (float)i / (float)RING_SAMPLES;
			const glm::vec3 out(std::cos(angle), 0.0f, std::sin(angle));

			const glm::ivec2 inside = PixelOf(*camera, image, OFF_CORNER + out * (REVEAL_RANGE - SHARP_EDGE - RING_SLACK));
			const glm::ivec2 outside = PixelOf(*camera, image, OFF_CORNER + out * (REVEAL_RANGE + RING_SLACK));

			CAPTURE(i);
			CHECK((int)image.At(inside.x, inside.y).r >= CLEAR_LOWEST);
			CHECK((int)image.At(outside.x, outside.y).r <= DARK_HIGHEST);
		};
	};

	struct FineFogFixture : RenderFixture
	{
		FineFogFixture() : RenderFixture(FINE_SIZE) { };
	};

	struct FineVulkanFogFixture : RenderFixture
	{
		FineVulkanFogFixture() : RenderFixture(FINE_SIZE, Loom::Backend::Vulkan) { };
	};

	constexpr glm::ivec2 FULL_HD{ 1920, 1080 };
	constexpr int CROWD_ACROSS = 32;
	constexpr int TIMED_FRAMES = 60;
	constexpr float CROWD_STEP = 0.01f;
	constexpr double MICROSECONDS_PER_MILLISECOND = 1000.0;

	struct FullHdFixture : RenderFixture
	{
		FullHdFixture() : RenderFixture(FULL_HD) { };
	};

	// The milliseconds a frame takes on average with a crowd of players
	// moving over ground filling the view, under fog or not.
	double CrowdFrame(RenderFixture& fixture, bool fogged)
	{
		const Playing playing(true);

		Loom::Shader& shader = *Loom::Material::SharedShader(UNLIT);

		Loom::Scene scene("fog crowd");
		Pump();

		Loom::GameObject* eye = scene.AddChild("Camera");
		Loom::GameObject* ground = scene.AddChild("Ground");
		Pump();

		eye->Attach<Loom::Camera>();
		eye->transform.position = glm::vec3(0.0f, CAMERA_HEIGHT, 0.0f);
		eye->transform.rotation = LOOK_DOWN;

		Flat(*ground, shader, FOG_GROUND_SIDE, 0.0f, glm::vec3(1.0f));

		if (fogged)
			ground->Attach<Loom::FogOfWarHost>();

		Pump();

		const float spacing = FOG_GROUND_SIDE / CROWD_ACROSS;
		const float start = (spacing - FOG_GROUND_SIDE) * 0.5f;
		std::vector<Loom::GameObject*> crowd;

		for (int x = 0; x < CROWD_ACROSS; x++)
			for (int z = 0; z < CROWD_ACROSS; z++)
				crowd.push_back(AgentAt(scene, "Player", glm::vec3(start + x * spacing, 0.0f, start + z * spacing), REVEAL_RANGE)->GetGameObject());

		fixture.Frame();

		const auto began = std::chrono::steady_clock::now();

		for (int frame = 0; frame < TIMED_FRAMES; frame++)
		{
			for (Loom::GameObject* agent : crowd)
				agent->transform.position = *std::as_const(agent->transform.position) + glm::vec3(CROWD_STEP, 0.0f, 0.0f);

			Pump();
			fixture.Frame();
		};

		const auto spent = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began);

		return (double)spent.count() / MICROSECONDS_PER_MILLISECOND / TIMED_FRAMES;
	};
};

TEST_SUITE("FogOfWar")
{
	TEST_CASE_FIXTURE(RenderFixture, "the fog draws unrevealed ground black, explored dimmed with its enemies hidden, and revealed clear")
	{
		ThreeStates(*this, "FogOfWar - three states");
	};

	TEST_CASE_FIXTURE(VulkanFogFixture, "on Vulkan the fog draws the three states as on OpenGL")
	{
		ThreeStates(*this, "FogOfWar - three states, Vulkan");
	};

	TEST_CASE_FIXTURE(FineFogFixture, "the fog's edge is round and sharp however coarse its triangles")
	{
		SmoothRing(*this, "FogOfWar - smooth edge");
	};

	TEST_CASE_FIXTURE(FineVulkanFogFixture, "on Vulkan the fog's edge is round and sharp however coarse its triangles")
	{
		SmoothRing(*this, "FogOfWar - smooth edge, Vulkan");
	};
};

TEST_SUITE("Performance" * doctest::skip())
{
	TEST_CASE_FIXTURE(FullHdFixture, "fog over full HD with a moving crowd of players")
	{
		const double bare = CrowdFrame(*this, false);
		const double fogged = CrowdFrame(*this, true);

		std::ostringstream report;
		report << CROWD_ACROSS * CROWD_ACROSS << " players at " << FULL_HD.x << "x" << FULL_HD.y << ": " << bare << " ms a frame bare, " << fogged << " ms fogged";
		MESSAGE(report.str());
	};
};

#endif

#pragma endregion

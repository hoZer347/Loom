#include "doctest.h"

#include "Render Support.h"

#ifndef __EMSCRIPTEN__

#include "Camera.h"
#include "Collider.h"
#include "EditableMesh.h"
#include "Engine.h"
#include "GameObject.h"
#include "Light.h"
#include "Material.h"
#include "Mesh.h"
#include "MeshCollider.h"
#include "Physics.h"
#include "Profiler.h"
#include "Scene.h"
#include "Shaders.h"
#include "Utilities/Clock.h"

#include "glm/glm.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using LoomTests::Image;
using LoomTests::Pump;


#pragma region Helpers

namespace
{
	// As many vehicles as a large battle holds, every one moving each frame.
	constexpr int VEHICLES = 1000;
	constexpr int COLUMNS = 40;
	constexpr float SPACING = 3.0f;

	// How far round its circle a vehicle drives a frame, and how wide that is.
	constexpr float STEP_DEGREES = 1.5f;
	constexpr float CIRCLE = 0.8f;
	constexpr float TURRET_DEGREES = 2.0f;
	constexpr float FULL_TURN = 360.0f;
	constexpr float HALF = 0.5f;

	// Rays cast down under each vehicle a frame, as a game settling it on the
	// ground casts them: its middle and its four corners.
	constexpr glm::vec2 PROBES[] =
	{
		{ 0.0f, 0.0f }, { -0.5f, -0.8f }, { 0.5f, -0.8f }, { -0.5f, 0.8f }, { 0.5f, 0.8f },
	};

	// How high over the land a ray starts, as a game with hills starts its own.
	constexpr float SKY = 100.0f;

	// The land the rays are cast at: a mesh of this many squares a side that
	// rolls this far under the vehicles, in waves this many radians across it.
	constexpr int LAND_SQUARES = 128;
	constexpr float LAND_DEPTH = 0.5f;
	constexpr float LAND_WAVES = 40.0f;

	// A square's two triangles, by its corners.
	constexpr glm::ivec2 SQUARE[] =
	{
		{ 0, 0 }, { 0, 1 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 1, 0 },
	};

	constexpr float GROUND_THICKNESS = 1.0f;
	constexpr float GROUND_MARGIN = 10.0f;

	constexpr glm::vec3 EYE(0.0f, 95.0f, 95.0f);
	constexpr float FAR_PLANE = 400.0f;
	constexpr glm::vec3 SUN_ROTATION(-55.0f, 30.0f, 0.0f);
	constexpr float SHADOW_EXTENT = 80.0f;

	constexpr glm::ivec2 WINDOW{ 1600, 900 };
	constexpr float CLEAR[] = { 0.0f, 0.0f, 1.0f, 1.0f };
	constexpr glm::vec3 GROUND_COLOUR(0.0f, 1.0f, 0.0f);
	constexpr glm::vec3 VEHICLE_COLOUR(1.0f, 0.0f, 0.0f);
	constexpr glm::vec3 COLLIDER_SIZE(1.3f, 1.0f, 1.7f);

	// Above a turret's GameObject, on top of its armour.
	constexpr float TURRET_TOP = 0.3f;

	// Frames drawn before any is timed, so every mesh is on the GPU, and the
	// frames timed after them.
	constexpr int WARM_FRAMES = 30;
	constexpr int TIMED_FRAMES = 200;

	// A part of a vehicle: a box this big, here under the part before it
	// that is this many levels up the vehicle, turned with the turret or not.
	struct Part
	{
		const char* name;
		int depth;
		glm::vec3 size;
		glm::vec3 position;
		bool drawn;
	};

	// Sixteen GameObjects four deep and eleven meshes, each mesh of its own
	// shape with its own Material, as a model split by material is.
	constexpr int TURRET = 7;
	constexpr Part PARTS[] =
	{
		{ "Model", 1, { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, false },
		{ "Hull", 2, { 1.0f, 0.4f, 1.6f }, { 0.0f, 0.4f, 0.0f }, true },
		{ "Frame", 2, { 1.1f, 0.1f, 1.7f }, { 0.0f, 0.2f, 0.0f }, true },
		{ "Tracks", 2, { 1.3f, 0.3f, 1.5f }, { 0.0f, 0.15f, 0.0f }, true },
		{ "Hull Team", 2, { 0.6f, 0.05f, 0.5f }, { 0.0f, 0.62f, -0.5f }, true },
		{ "Hull Glow", 2, { 0.2f, 0.05f, 0.1f }, { 0.0f, 0.62f, 0.7f }, true },
		{ "Health Bar", 1, { 1.0f, 1.0f, 1.0f }, { 0.0f, 1.6f, 0.0f }, false },
		{ "Turret", 2, { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.6f, 0.0f }, false },
		{ "Turret Armour", 3, { 0.7f, 0.3f, 0.8f }, { 0.0f, 0.15f, 0.0f }, true },
		{ "Turret Team", 3, { 0.4f, 0.04f, 0.4f }, { 0.0f, 0.32f, 0.0f }, true },
		{ "Turret Metal", 3, { 0.3f, 0.1f, 0.3f }, { 0.0f, 0.35f, 0.1f }, true },
		{ "Turret Glow", 3, { 0.1f, 0.06f, 0.1f }, { 0.2f, 0.33f, 0.2f }, true },
		{ "Gun Pivot", 3, { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.15f, -0.4f }, false },
		{ "Gun", 4, { 0.12f, 0.12f, 0.9f }, { 0.0f, 0.0f, -0.45f }, true },
		{ "Gun Glow", 4, { 0.14f, 0.14f, 0.08f }, { 0.0f, 0.0f, -0.9f }, true },
	};

	// White, lit and shadowed, as a project's starter shader is.
	const std::string LIT =
		"// ===SETTINGS===\n"
		"shading = on\n"
		"shadows = on\n"
		"// ===VERTEX===\n"
		"layout(location = 0) in vec3 aPos;\n"
		"uniform mat4 u_model;\n"
		"uniform mat4 u_viewProjection;\n"
		"void main() { gl_Position = u_viewProjection * u_model * vec4(aPos, 1.0); }\n"
		"// ===FRAGMENT===\n"
		"uniform vec3 u_color;\n"
		"out vec4 FragColor;\n"
		"void main() { FragColor = vec4(u_color, 1.0); }\n";

	double MillisecondsSince(const std::chrono::steady_clock::time_point& start)
	{
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	};

	// What a stage took each timed frame. Whatever else the machine is doing
	// lengthens some frames, so the least is what the stage itself costs, and
	// the middle what it cost this run.
	struct Timings
	{
		void Add(double milliseconds) { m_frames.push_back(milliseconds); };

		double Middle()
		{
			std::sort(m_frames.begin(), m_frames.end());

			return m_frames[m_frames.size() / 2];
		};

		double Least() const { return *std::min_element(m_frames.begin(), m_frames.end()); };

	private:
		std::vector<double> m_frames;
	};

	// Puts Engine::clearColor back once a case that sets it is done.
	struct ClearedTo
	{
		explicit ClearedTo(const float* colour)
		{
			std::copy_n(Loom::Engine::clearColor, std::size(m_previous), m_previous);
			std::copy_n(colour, std::size(m_previous), Loom::Engine::clearColor);
		};

		~ClearedTo() { std::copy_n(m_previous, std::size(m_previous), Loom::Engine::clearColor); };

	private:
		float m_previous[std::size(Loom::Engine::clearColor)];
	};

	// Records every frame's stages for as long as it lives.
	struct Profiled
	{
		Profiled()
		{
			Loom::Profiler::SetRecording(true);
			Loom::Profiler::SetEveryFrame(true);
		};

		~Profiled()
		{
			Loom::Profiler::SetEveryFrame(false);
			Loom::Profiler::SetRecording(false);
		};
	};

	// The triangles of land as wide as field, none of it above y = 0.
	std::vector<float> Land(const glm::vec2& field)
	{
		std::vector<float> vertices;

		for (int row = 0; row < LAND_SQUARES; row++)
			for (int column = 0; column < LAND_SQUARES; column++)
				for (const glm::ivec2& corner : SQUARE)
				{
					const glm::vec2 across = glm::vec2(column + corner.x, row + corner.y) / (float)LAND_SQUARES;
					const float wave = std::sin(across.x * LAND_WAVES) * std::cos(across.y * LAND_WAVES);

					vertices.push_back((across.x - HALF) * field.x);
					vertices.push_back((wave - 1.0f) * HALF * LAND_DEPTH);
					vertices.push_back((across.y - HALF) * field.y);
				};

		return vertices;
	};

	// VEHICLES vehicles on a ground under a sun that casts shadows, seen
	// whole by a camera above them.
	struct Fleet
	{
		Fleet() :
			m_source(LIT),
			shader("fleet", m_source),
			scene("fleet")
		{
			Pump();

			const int rows = (VEHICLES + COLUMNS - 1) / COLUMNS;
			const glm::vec2 field(COLUMNS * SPACING + GROUND_MARGIN, rows * SPACING + GROUND_MARGIN);

			Loom::GameObject* sun = scene.AddChild("Sun");
			Loom::GameObject* eye = scene.AddChild("Camera");
			Loom::GameObject* ground = scene.AddChild("Ground");
			Pump();

			sun->transform.rotation = SUN_ROTATION;
			sun->Attach<Loom::Light>()->shadowExtent = SHADOW_EXTENT;

			eye->transform.position = EYE;
			camera = eye->Attach<Loom::Camera>();
			camera->lookAtTarget = true;
			camera->farPlane = FAR_PLANE;

			ground->transform.position = glm::vec3(0.0f, -GROUND_THICKNESS * HALF, 0.0f);
			ground->transform.scale = glm::vec3(field.x, GROUND_THICKNESS, field.y);
			Paint(*ground, GROUND_COLOUR);
			Loom::EditableMesh::Cube(1.0f).WriteTo(*ground->Attach<Loom::Mesh>());

			// Under the ground that is drawn, and with no Material never drawn.
			Loom::GameObject* under = scene.AddChild("Land");
			Pump();

			under->Attach<Loom::Mesh>()->m_vertices = Land(field);
			land = under->Attach<Loom::MeshCollider>();

			std::vector<Loom::EditableMesh> shapes;

			for (const Part& part : PARTS)
				shapes.push_back(Loom::EditableMesh::Cube(part.size.x));

			for (int i = 0; i < VEHICLES; i++)
			{
				Loom::GameObject* vehicle = scene.AddChild("Vehicle");
				Pump();

				vehicle->Attach<Loom::BoxCollider>()->size = COLLIDER_SIZE;

				std::vector<Loom::GameObject*> above{ vehicle };

				for (size_t p = 0; p < std::size(PARTS); p++)
				{
					const Part& part = PARTS[p];

					above.resize(part.depth);
					Loom::GameObject* made = above.back()->AddChild(part.name);
					Pump();

					above.push_back(made);
					made->transform.position = part.position;

					if (p == TURRET)
						turrets.push_back(made);

					if (!part.drawn)
						continue;

					made->transform.scale = part.size / part.size.x;
					Paint(*made, VEHICLE_COLOUR);
					shapes[p].WriteTo(*made->Attach<Loom::Mesh>());
				};

				centres.push_back(glm::vec3(
					(i % COLUMNS - (COLUMNS - 1) * HALF) * SPACING,
					0.0f,
					(i / COLUMNS - (rows - 1) * HALF) * SPACING));
				vehicles.push_back(vehicle);
			};

			Pump();
			Move();
		};

		// Every vehicle a step further round its circle, facing along it, and
		// every turret turned a little more.
		void Move()
		{
			m_frame++;

			for (size_t i = 0; i < vehicles.size(); i++)
			{
				const float degrees = std::fmod(m_frame * STEP_DEGREES + i * FULL_TURN / COLUMNS, FULL_TURN);
				const float radians = glm::radians(degrees);

				vehicles[i]->transform.position = centres[i] + glm::vec3(std::cos(radians), 0.0f, -std::sin(radians)) * CIRCLE;
				vehicles[i]->transform.rotation = glm::vec3(0.0f, degrees, 0.0f);
				turrets[i]->transform.rotation = glm::vec3(0.0f, std::fmod(m_frame * TURRET_DEGREES, FULL_TURN), 0.0f);
			};
		};

		// The rays a game would cast to stand every vehicle on the land, each
		// at the land's own collider as a game that knows its ground casts
		// them, answering how many of them found it.
		int Settle() const
		{
			int found = 0;

			for (const Loom::GameObject* vehicle : vehicles)
			{
				const glm::mat4 world = vehicle->WorldMatrix();

				for (const glm::vec2& probe : PROBES)
				{
					const glm::vec3 over(world * glm::vec4(probe.x, 0.0f, probe.y, 1.0f));
					Loom::RaycastHit hit;

					if (land->Raycast({ glm::vec3(over.x, SKY, over.z), glm::vec3(0.0f, -1.0f, 0.0f) }, hit))
						found++;
				};
			};

			return found;
		};

	private:
		void Paint(Loom::GameObject& object, const glm::vec3& colour)
		{
			Loom::Material* material = object.Attach<Loom::Material>();
			material->shader = &shader;
			material->color = colour;
		};

		std::istringstream m_source;
		int m_frame = 0;

	public:
		Loom::Shader shader;
		Loom::Scene scene;
		Loom::Camera* camera = nullptr;
		Loom::MeshCollider* land = nullptr;

		std::vector<Loom::GameObject*> vehicles{ };
		std::vector<Loom::GameObject*> turrets{ };
		std::vector<glm::vec3> centres{ };
	};

	// The Engine on a window as big as a game's.
	struct FleetFixture : LoomTests::RenderFixture
	{
		FleetFixture() : RenderFixture(WINDOW) { };
	};

	// What the main thread's stages averaged over the profiler's window, each
	// under the stage it ran in.
	std::string Stages()
	{
		std::ostringstream stages;
		stages << std::fixed << std::setprecision(3);

		if (!Loom::Profiler::Threads().empty())
			for (const Loom::Profiler::Row& row : Loom::Profiler::Threads().front().rows)
				stages << "\n  " << std::string((size_t)row.depth * 2, ' ') << row.name << " " << row.average;

		return stages.str();
	};
};

#pragma endregion


TEST_SUITE("Performance" * doctest::skip())
{
	TEST_CASE_FIXTURE(FleetFixture, "a thousand moving vehicles of eleven meshes each are stepped, settled and drawn with shadows in a fraction of a frame")
	{
		// A frame at a hundred a second is 10 ms, and the engine's share of
		// it for a fleet like this is half, which leaves a game's own scripts
		// the other half. Held to each stage's quickest frame, as the rest of
		// the suite is timed, so that a busy machine does not fail it.
		constexpr double MOST_ENGINE = 5.0;

		const ClearedTo cleared(CLEAR);

		Fleet fleet;
		REQUIRE(fleet.shader.instanced_id != 0);
		REQUIRE(fleet.shader.shadow_instanced_id != 0);

		Loom::Renderer& renderer = *Loom::Renderer::Get();

		Timings physics, settle, render, shown;
		double engine = 0.0;
		int found = 0;

		{
			std::optional<Profiled> profiled;

			for (int frame = 0; frame < WARM_FRAMES + TIMED_FRAMES; frame++)
			{
				const bool timed = frame >= WARM_FRAMES;

				if (timed && !profiled)
					profiled.emplace();

				fleet.Move();
				Loom::Utilities::Tick();

				auto start = std::chrono::steady_clock::now();
				fleet.scene.Physics();
				const double stepped = MillisecondsSince(start);

				start = std::chrono::steady_clock::now();
				found = fleet.Settle();
				const double settled = MillisecondsSince(start);

				start = std::chrono::steady_clock::now();
				renderer.BeginFrame();
				renderer.Clear(Loom::Engine::clearColor, true);
				fleet.scene.Render();
				const double drawn = MillisecondsSince(start);

				renderer.EndFrame();

				if (timed)
				{
					physics.Add(stepped);
					settle.Add(settled);
					render.Add(drawn);
					shown.Add(MillisecondsSince(start));
				};

				Loom::Profiler::EndFrame();
			};

			engine = physics.Least() + settle.Least() + render.Least();

			std::ostringstream report;
			report << VEHICLES << " vehicles, the middle frame and the least: physics " << physics.Middle() << " and " << physics.Least()
				<< " ms, settling " << settle.Middle() << " and " << settle.Least()
				<< " ms, drawing " << render.Middle() << " and " << render.Least()
				<< " ms, " << shown.Middle() << " and " << shown.Least() << " ms once shown, "
				<< engine << " ms for the least of the three" << Stages();
			MESSAGE(report.str());
		};

		// Every vehicle is where it was moved to, red on the green ground.
		const Image image = Draw([&fleet]() { fleet.scene.Render(); });
		const glm::mat4 view = fleet.camera->ViewProjection((float)image.width / image.height);
		int drawn = 0;

		for (const Loom::GameObject* turret : fleet.turrets)
		{
			const glm::vec4 clip = view * turret->WorldMatrix() * glm::vec4(0.0f, TURRET_TOP, 0.0f, 1.0f);
			const glm::ivec2 pixel((clip.x / clip.w + 1.0f) * HALF * image.width, (1.0f - clip.y / clip.w) * HALF * image.height);

			if (pixel.x < 0 || pixel.y < 0 || pixel.x >= image.width || pixel.y >= image.height)
				continue;

			const glm::u8vec3 colour = image.At(pixel.x, pixel.y);
			drawn += colour.r > colour.g && colour.r > colour.b;
		};

		CHECK(drawn == VEHICLES);
		CHECK(found == VEHICLES * (int)std::size(PROBES));

		CHECK(engine <= MOST_ENGINE);
	};
};

#endif

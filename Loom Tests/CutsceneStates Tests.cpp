#include "doctest.h"

// The states run by the clock, which reads GLFW's time, and the web's clock cannot be
// slept on here.
#ifndef __EMSCRIPTEN__

#include "Test Support.h"

#include "Camera.h"
#include "GameObject.h"
#include "Input.h"
#include "Scene.h"
#include "Utilities/Clock.h"
#include "Utilities/CutsceneCamera.h"
#include "Utilities/CutsceneStates.h"
#include "Utilities/StateMachine.h"

#include "GLFW/glfw3.h"
#include "glm/glm.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>

using LoomTests::Pump;

#pragma region Helpers

namespace
{
	// More frames than anything here takes, each long enough for the clock to see it pass.
	constexpr int MOST_FRAMES = 300;
	constexpr std::chrono::milliseconds FRAME_LENGTH{ 5 };

	// Fast enough that a walk or a zoom here is over in a fraction of a second.
	constexpr float QUICK = 40.0f;

	constexpr float NEAR = 1e-3f;

	// The camera as a scene would hold one: up and back from the origin, looking at it.
	const glm::vec3 EYE{ 0.0f, 10.0f, 10.0f };
	const glm::vec3 ORIGIN{ 0.0f };

	bool Near(
		const glm::vec3& actual,
		const glm::vec3& expected)
	{
		return glm::length(actual - expected) <= NEAR;
	};

	// Where a cutscene state proceeds to.
	struct After final : Loom::StateOf<Loom::StateMachineBase>
	{
	};

	// A scene with a camera rig, a machine to run the cutscene on and two actors.
	struct Stage
	{
		Stage()
		{
			glfwInit();
			ReleaseKeys();

			eye = scene.AddChild("Camera");
			Pump();

			eye->transform.position = EYE;
			camera = eye->Attach<Loom::Camera>();
			camera->lookAtTarget = true;
			camera->target = ORIGIN;
			rig = eye->Attach<Loom::CutsceneCamera>();
			rig->focalSmoothTime = 0.0f;

			director = scene.AddChild("Director");
			first = scene.AddChild("First");
			second = scene.AddChild("Second");
			Pump();

			machine = director->Attach<Loom::Basic::StateMachine>();
			Pump();

			machine->StartMachine();
			Frame();
		};

		~Stage()
		{
			ReleaseKeys();
			glfwTerminate();
		};

		static void ReleaseKeys()
		{
			for (const Loom::Key key : { Loom::Key::Space, Loom::Key::Escape, Loom::Key::Tab })
				Loom::Input::OnKey((int)key, false);

			Loom::Input::Tick();
			Loom::Input::Tick();
		};

		void Frame()
		{
			std::this_thread::sleep_for(FRAME_LENGTH);
			Loom::Utilities::Tick();
			Loom::Input::Tick();
			scene.Update();
			Loom::Utilities::Update();
		};

		// Frames until the machine has moved off state, or MOST_FRAMES pass. The frames it took.
		int RunOut(const Loom::StateBase* state)
		{
			int frames = 0;

			while (frames < MOST_FRAMES
				&& machine->Current() == state)
			{
				Frame();
				frames++;
			};

			return frames;
		};

		// One press of key, seen on the next frame.
		void Press(Loom::Key key)
		{
			Loom::Input::OnKey((int)key, true);
			Frame();
			Loom::Input::OnKey((int)key, false);
		};

		// Runs state with one queued after it to proceed to.
		void Play(const std::shared_ptr<Loom::StateBase>& state)
		{
			machine->Queue(std::make_shared<After>());
			machine->Enter(state);
		};

		template <typename _State>
		std::shared_ptr<_State> Enter()
		{
			std::shared_ptr<_State> state = std::make_shared<_State>();

			Play(state);

			return state;
		};

		Loom::Scene scene{ "Cutscene" };
		Loom::GameObject* eye = nullptr;
		Loom::GameObject* director = nullptr;
		Loom::GameObject* first = nullptr;
		Loom::GameObject* second = nullptr;
		Loom::Camera* camera = nullptr;
		Loom::CutsceneCamera* rig = nullptr;
		Loom::Basic::StateMachine* machine = nullptr;
	};
};

#pragma endregion


TEST_SUITE("CutsceneStates")
{
	#pragma region CutsceneCamera

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the rig stays out of the camera's way until a cutscene takes it")
	{
		Stage stage;

		stage.Frame();

		CHECK_FALSE(stage.rig->IsTaken());
		CHECK(Near(stage.eye->transform.position, EYE));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "taking the rig reads where the camera looks, so the view does not jump")
	{
		Stage stage;

		stage.rig->Take();
		stage.Frame();

		CHECK(stage.rig->IsTaken());
		CHECK(Near(stage.rig->FocalPoint(), ORIGIN));
		CHECK(stage.rig->ZoomHeight() == doctest::Approx(EYE.y));
		CHECK(Near(stage.eye->transform.position, EYE));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a camera looking down its own axis has its focal point where that meets the ground")
	{
		Stage stage;
		const glm::vec3 below{ 3.0f, 0.0f, -2.0f };

		stage.camera->lookAtTarget = false;
		stage.eye->transform.position = below + glm::vec3(0.0f, EYE.y, 0.0f);
		stage.eye->transform.rotation = glm::vec3(-90.0f, 0.0f, 0.0f);

		stage.rig->Take();

		CHECK(Near(stage.rig->FocalPoint(), below));
		CHECK(stage.camera->lookAtTarget);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a level camera aims ahead of itself, and a zoom lifts it over that point")
	{
		Stage stage;
		const glm::vec3 level{ 0.0f, 0.0f, 5.0f };
		constexpr float height = 3.0f;

		stage.camera->lookAtTarget = false;
		stage.eye->transform.position = level;

		stage.rig->Take();

		CHECK(stage.camera->lookAtTarget);
		CHECK(glm::length(stage.rig->FocalPoint() - level) > NEAR);
		CHECK(stage.rig->FocalPoint().z < level.z);

		std::shared_ptr<Loom::St_Cs_ZoomTo> zoom = std::make_shared<Loom::St_Cs_ZoomTo>();
		zoom->targetHeight = height;
		zoom->speed = QUICK;
		stage.Play(zoom);
		stage.RunOut(zoom.get());

		CHECK(stage.machine->Current() != zoom.get());
		CHECK(stage.eye->transform.position->y == doctest::Approx(stage.rig->FocalPoint().y + height));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the focal point eases to where it was sent rather than jumping")
	{
		Stage stage;
		const glm::vec3 there{ 4.0f, 0.0f, 0.0f };

		stage.rig->focalSmoothTime = 0.1f;
		stage.rig->FocusOn(there);
		stage.Frame();

		CHECK(stage.rig->FocalPoint().x > 0.0f);
		CHECK(stage.rig->FocalPoint().x < there.x);

		for (int frame = 0; frame < MOST_FRAMES && !Near(stage.rig->FocalPoint(), there); frame++)
			stage.Frame();

		CHECK(Near(stage.rig->FocalPoint(), there));
		CHECK(Near(stage.eye->transform.position, there + (EYE - ORIGIN)));
		CHECK(Near(*stage.camera->target, there));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a zoom moves the camera along its line to the focal point")
	{
		Stage stage;
		constexpr float height = 4.0f;

		stage.rig->SetZoomHeight(height);

		CHECK(stage.rig->ZoomHeight() == doctest::Approx(height));
		CHECK(Near(stage.eye->transform.position, glm::vec3(0.0f, height, height)));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "keepY leaves the focal point's height as it was")
	{
		Stage stage;

		stage.rig->FocusOn(glm::vec3(1.0f, 5.0f, 2.0f), true);

		CHECK(Near(stage.rig->FocalTarget(), glm::vec3(1.0f, 0.0f, 2.0f)));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a state finds the rig anywhere in its machine's scene")
	{
		Stage stage;

		CHECK(Loom::CutsceneCamera::Of(*stage.director) == stage.rig);
	};

	#pragma endregion

	#pragma region St_Cs_FocusOn

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_FocusOn pans to its target and proceeds once its time is up")
	{
		Stage stage;
		stage.first->transform.position = glm::vec3(5.0f, 0.0f, 0.0f);

		std::shared_ptr<Loom::St_Cs_FocusOn> focus = std::make_shared<Loom::St_Cs_FocusOn>();
		focus->target = stage.first;
		focus->duration = 0.1f;
		stage.Play(focus);

		CHECK(Near(stage.rig->FocalTarget(), *stage.first->transform.position));

		// Game time, which is what the state counts down, so a slow frame cannot fool it.
		float played = 0.0f;
		float lastFrame = 0.0f;

		for (int frame = 0; frame < MOST_FRAMES && stage.machine->Current() == focus.get(); frame++)
		{
			stage.Frame();
			lastFrame = Loom::Time::DeltaTime();
			played += lastFrame;
		};

		CHECK(stage.machine->Current() != focus.get());
		CHECK(played >= focus->duration);
		CHECK(played - lastFrame < focus->duration);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_FocusOn with no target proceeds on its first frame")
	{
		Stage stage;
		const std::shared_ptr<Loom::St_Cs_FocusOn> focus = stage.Enter<Loom::St_Cs_FocusOn>();

		CHECK(stage.machine->Current() == focus.get());
		CHECK(stage.RunOut(focus.get()) == 1);
		CHECK_FALSE(stage.rig->IsTaken());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Space skips St_Cs_FocusOn")
	{
		Stage stage;
		std::shared_ptr<Loom::St_Cs_FocusOn> focus = std::make_shared<Loom::St_Cs_FocusOn>();
		focus->target = stage.first;
		focus->duration = 60.0f;
		stage.Play(focus);

		stage.Press(Loom::Key::Space);

		CHECK(stage.machine->Current() != focus.get());
	};

	#pragma endregion

	#pragma region St_Cs_ZoomTo

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_ZoomTo moves the camera to its height and proceeds")
	{
		Stage stage;
		std::shared_ptr<Loom::St_Cs_ZoomTo> zoom = std::make_shared<Loom::St_Cs_ZoomTo>();
		zoom->targetHeight = 6.0f;
		zoom->speed = QUICK;
		stage.Play(zoom);

		stage.Frame();

		CHECK(stage.rig->ZoomHeight() < EYE.y);
		CHECK(stage.rig->ZoomHeight() >= zoom->targetHeight);

		stage.RunOut(zoom.get());

		CHECK(stage.machine->Current() != zoom.get());
		CHECK(stage.rig->ZoomHeight() == doctest::Approx(zoom->targetHeight));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Escape skips St_Cs_ZoomTo straight to its height")
	{
		Stage stage;
		std::shared_ptr<Loom::St_Cs_ZoomTo> zoom = std::make_shared<Loom::St_Cs_ZoomTo>();
		zoom->targetHeight = 30.0f;
		zoom->speed = 0.01f;
		stage.Play(zoom);

		stage.Press(Loom::Key::Escape);

		CHECK(stage.machine->Current() != zoom.get());
		CHECK(stage.rig->ZoomHeight() == doctest::Approx(zoom->targetHeight));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_ZoomTo with no rig in the scene proceeds")
	{
		Loom::Scene scene{ "No rig" };
		Loom::GameObject* director = scene.AddChild("Director");
		Pump();

		Loom::Basic::StateMachine* machine = director->Attach<Loom::Basic::StateMachine>();
		Pump();

		machine->StartMachine();

		const std::shared_ptr<Loom::St_Cs_ZoomTo> zoom = std::make_shared<Loom::St_Cs_ZoomTo>();
		machine->Queue(std::make_shared<After>());
		machine->Enter(zoom);
		machine->Advance(0.0f);

		CHECK(machine->Current() != zoom.get());
	};

	#pragma endregion

	#pragma region St_Cs_PathTo

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_PathTo walks everyone at once along their waypoints")
	{
		Stage stage;
		const glm::vec3 corner{ 2.0f, 0.0f, 0.0f };
		const glm::vec3 end{ 2.0f, 0.0f, 2.0f };
		const glm::vec3 elsewhere{ -3.0f, 0.0f, 0.0f };

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->Add(stage.first, { corner, end }, QUICK);
		path->Add(stage.second, { elsewhere }, QUICK);
		stage.Play(path);

		stage.Frame();

		CHECK(stage.first->transform.position->x > 0.0f);
		CHECK(stage.second->transform.position->x < 0.0f);

		stage.RunOut(path.get());

		CHECK(stage.machine->Current() != path.get());
		CHECK(Near(stage.first->transform.position, end));
		CHECK(Near(stage.second->transform.position, elsewhere));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a Sequential St_Cs_PathTo walks each entry after the last")
	{
		Stage stage;
		const glm::vec3 there{ 4.0f, 0.0f, 0.0f };

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->mode = Loom::CutscenePathMode::Sequential;
		path->Add(stage.first, { there }, QUICK);
		path->Add(stage.second, { there }, QUICK);
		stage.Play(path);

		for (int frame = 0; frame < MOST_FRAMES && !Near(stage.first->transform.position, there); frame++)
		{
			stage.Frame();

			CHECK(Near(stage.second->transform.position, ORIGIN));
		};

		stage.RunOut(path.get());

		CHECK(Near(stage.first->transform.position, there));
		CHECK(Near(stage.second->transform.position, there));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Space puts every walker of St_Cs_PathTo at its end, entries still to come too")
	{
		Stage stage;
		const glm::vec3 far{ 100.0f, 0.0f, 0.0f };
		const glm::vec3 farther{ 0.0f, 0.0f, 200.0f };

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->mode = Loom::CutscenePathMode::Sequential;
		path->Add(stage.first, { far }, 1.0f);
		path->Add(stage.second, { farther }, 1.0f);
		stage.Play(path);

		stage.Press(Loom::Key::Space);

		CHECK(Near(stage.first->transform.position, far));
		CHECK(Near(stage.second->transform.position, farther));
		CHECK(stage.RunOut(path.get()) <= 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_PathTo with nothing to walk proceeds on its first frame")
	{
		Stage stage;
		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->Add(nullptr, { glm::vec3(1.0f) });
		path->Add(stage.first, { });
		stage.Play(path);

		CHECK(stage.machine->Current() == path.get());
		CHECK(stage.RunOut(path.get()) == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_PathTo walks a child to world waypoints through its parent")
	{
		Stage stage;
		const glm::vec3 there{ 1.0f, 0.0f, 1.0f };

		stage.first->transform.position = glm::vec3(10.0f, 0.0f, 0.0f);
		Loom::GameObject* rider = stage.first->AddChild("Rider");
		Pump();

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->Add(rider, { there }, QUICK);
		stage.Play(path);
		stage.RunOut(path.get());

		CHECK(Near(Loom::WorldPosition(*rider), there));
		CHECK(Near(rider->transform.position, there - glm::vec3(10.0f, 0.0f, 0.0f)));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_PathTo can be entered again and walks afresh")
	{
		Stage stage;
		const glm::vec3 there{ 1.0f, 0.0f, 0.0f };

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->Add(stage.first, { there }, QUICK);

		stage.Play(path);
		stage.RunOut(path.get());

		stage.first->transform.position = ORIGIN;
		stage.Play(path);
		stage.RunOut(path.get());

		CHECK(Near(stage.first->transform.position, there));
	};

	#pragma endregion

	#pragma region St_Cs_RelativePathTo

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_RelativePathTo takes its waypoints from where each walker stood")
	{
		Stage stage;
		const glm::vec3 step{ 0.0f, 0.0f, 2.0f };
		const glm::vec3 firstStart{ 1.0f, 0.0f, 0.0f };
		const glm::vec3 secondStart{ -1.0f, 0.0f, 0.0f };

		stage.first->transform.position = firstStart;
		stage.second->transform.position = secondStart;

		std::shared_ptr<Loom::St_Cs_RelativePathTo> path = std::make_shared<Loom::St_Cs_RelativePathTo>();
		path->Add({ stage.first, stage.second }, { step, step * 2.0f }, QUICK);
		stage.Play(path);
		stage.RunOut(path.get());

		CHECK(stage.machine->Current() != path.get());
		CHECK(Near(stage.first->transform.position, firstStart + step * 2.0f));
		CHECK(Near(stage.second->transform.position, secondStart + step * 2.0f));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_RelativePathTo with trackCamera keeps the camera over the walker, at its own height")
	{
		Stage stage;
		const glm::vec3 step{ 6.0f, 0.0f, 0.0f };

		stage.first->transform.position = glm::vec3(0.0f, 2.0f, 0.0f);

		std::shared_ptr<Loom::St_Cs_RelativePathTo> path = std::make_shared<Loom::St_Cs_RelativePathTo>();
		path->trackCamera = true;
		path->Add(stage.first, { step }, QUICK);
		stage.Play(path);

		CHECK(stage.rig->IsTaken());

		stage.Frame();

		CHECK(stage.rig->FocalTarget().x == doctest::Approx(stage.first->transform.position->x));
		CHECK(stage.rig->FocalTarget().y == doctest::Approx(ORIGIN.y));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a skipped St_Cs_RelativePathTo sends the camera to where its walker ended")
	{
		Stage stage;
		const glm::vec3 step{ 50.0f, 0.0f, 0.0f };

		std::shared_ptr<Loom::St_Cs_RelativePathTo> path = std::make_shared<Loom::St_Cs_RelativePathTo>();
		path->trackCamera = true;
		path->Add(stage.first, { step }, 1.0f);
		stage.Play(path);

		stage.Press(Loom::Key::Space);

		CHECK(Near(stage.rig->FocalTarget(), step));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "St_Cs_RelativePathTo leaves the camera alone without trackCamera")
	{
		Stage stage;

		std::shared_ptr<Loom::St_Cs_RelativePathTo> path = std::make_shared<Loom::St_Cs_RelativePathTo>();
		path->Add(stage.first, { glm::vec3(1.0f, 0.0f, 0.0f) }, QUICK);
		stage.Play(path);
		stage.RunOut(path.get());

		CHECK_FALSE(stage.rig->IsTaken());
		CHECK(Near(stage.eye->transform.position, EYE));
	};

	#pragma endregion

	#pragma region Pace

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Tab held runs a cutscene at double speed")
	{
		Stage stage;
		const glm::vec3 far{ 1000.0f, 0.0f, 0.0f };
		constexpr int frames = 10;

		std::shared_ptr<Loom::St_Cs_PathTo> path = std::make_shared<Loom::St_Cs_PathTo>();
		path->Add({ stage.first }, { far }, 1.0f);
		stage.Play(path);

		float plain = 0.0f;
		float hurried = 0.0f;

		for (int frame = 0; frame < frames; frame++)
		{
			const float before = stage.first->transform.position->x;

			stage.Frame();
			plain += (stage.first->transform.position->x - before) / std::max(Loom::Time::DeltaTime(), NEAR);
		};

		Loom::Input::OnKey((int)Loom::Key::Tab, true);

		for (int frame = 0; frame < frames; frame++)
		{
			const float before = stage.first->transform.position->x;

			stage.Frame();
			hurried += (stage.first->transform.position->x - before) / std::max(Loom::Time::DeltaTime(), NEAR);
		};

		CHECK(hurried == doctest::Approx(plain * 2.0f).epsilon(0.05));
	};

	#pragma endregion
};

#endif

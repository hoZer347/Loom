#include "doctest.h"

#include "Test Support.h"

#include "Collider.h"
#include "Collision.h"
#include "ComponentRegistry.h"
#include "Jobs.h"
#include "Mesh.h"
#include "MeshCollider.h"
#include "Physics.h"
#include "Rigidbody.h"
#include "Scene.h"

#include "glm/glm.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using LoomTests::Pump;


#pragma region Helpers

namespace
{
	// Steps a second takes, and how close a resting body has to settle.
	const int SECOND = (int)std::round(1.0f / Loom::Physics::FixedDeltaTime());
	constexpr float REST = 0.03f;

	constexpr float FLOOR_SIZE = 40.0f;
	constexpr float HALF = 0.5f;

	// Slower than this counts as still; the share a speed may be off by.
	constexpr float STILL = 0.1f;
	constexpr float CLOSE = 0.01f;

	// Of a uniform box about its centre, by its half extents; of a solid
	// sphere, by its radius.
	constexpr float BOX_INERTIA = 1.0f / 3.0f;
	constexpr float SPHERE_INERTIA = 2.0f / 5.0f;

	float Gravity()
	{
		return -Loom::Physics::GetGravity().y;
	};

	// Steps the scene's physics for seconds.
	void Run(Loom::Scene& scene, float seconds)
	{
		for (int step = 0; step < (int)(seconds * SECOND); step++)
			scene.Physics();
	};

	Loom::GameObject* Spawn(Loom::Scene& scene, const std::string& name, const glm::vec3& position, Loom::GameObject* parent = nullptr)
	{
		Loom::GameObject* object = parent ? parent->AddChild(name) : scene.AddChild(name);
		Pump();

		object->transform.position = position;

		return object;
	};

	// A static box whose top is at y = 0.
	void Floor(Loom::Scene& scene)
	{
		Loom::GameObject* floor = Spawn(scene, "Floor", glm::vec3(0.0f, -0.5f, 0.0f));
		floor->Attach<Loom::BoxCollider>()->size = glm::vec3(FLOOR_SIZE, 1.0f, FLOOR_SIZE);
		Pump();
	};

	template <typename Shape>
	Loom::Rigidbody* Body(Loom::Scene& scene, const glm::vec3& position, Shape** shape = nullptr)
	{
		Loom::GameObject* object = Spawn(scene, "Body", position);

		Shape* collider = object->Attach<Shape>();
		Loom::Rigidbody* body = object->Attach<Loom::Rigidbody>();
		Pump();

		if (shape)
			*shape = collider;

		return body;
	};

	glm::vec3 Position(const Loom::Rigidbody& body)
	{
		return glm::vec3(body.GetGameObject()->WorldMatrix()[3]);
	};

	// Records what it is told about collisions and triggers.
	struct Toucher final : Loom::Component<Toucher>
	{
		void OnCollisionEnter(const Loom::Collision& collision) override { Record("enter", collision); };
		void OnCollisionStay(const Loom::Collision& collision) override { Record("stay", collision); };
		void OnCollisionExit(const Loom::Collision& collision) override { Record("exit", collision); };

		void OnTriggerEnter(Loom::Collider&) override { events.push_back("trigger enter"); };
		void OnTriggerStay(Loom::Collider&) override { events.push_back("trigger stay"); };
		void OnTriggerExit(Loom::Collider&) override { events.push_back("trigger exit"); };

		size_t Count(const std::string& event) const
		{
			return (size_t)std::count(events.begin(), events.end(), event);
		};

		std::vector<std::string> events{ };
		std::vector<Loom::Collision> collisions{ };

	private:
		void Record(const std::string& event, const Loom::Collision& collision)
		{
			events.push_back(event);
			collisions.push_back(collision);
		};
	};
};

#pragma endregion


TEST_SUITE("Rigidbody")
{
	#pragma region Settings

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "drag below none is taken as none")
	{
		Loom::Scene scene("dragging");
		Pump();

		Loom::GameObject* object = Spawn(scene, "Dragged", glm::vec3(0.0f));
		Loom::Rigidbody* dragged = object->Attach<Loom::Rigidbody>();

		// Enough below none that a step's share of it cancels the one it divides by.
		dragged->drag = -(float)SECOND;
		dragged->angularDrag = -(float)SECOND;
		dragged->angularVelocity = glm::vec3(1.0f);
		Pump();

		scene.Physics();

		CHECK(dragged->velocity.y == doctest::Approx(-Gravity() / SECOND));
		CHECK(dragged->angularVelocity == glm::vec3(1.0f));
	};

	TEST_CASE("a fixed step that is not above zero and finite is refused")
	{
		const float step = Loom::Physics::FixedDeltaTime();

		for (const float refused : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
		{
			Loom::Physics::SetFixedDeltaTime(refused);

			CHECK(Loom::Physics::FixedDeltaTime() == step);
		};
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a rigidbody is a component the editor can add by name")
	{
		Loom::Scene scene("rigidbody by name");
		Pump();

		Loom::ComponentBase* created = Loom::ComponentRegistry::Create("Rigidbody", scene.GetRoot());
		Pump();

		CHECK(dynamic_cast<Loom::Rigidbody*>(created) != nullptr);
	};

	#pragma endregion

	TEST_CASE("a frame's steps keep up with a high rate, and catch up by no more than a few sixtieths")
	{
		constexpr float high_rate = 1000.0f;
		const float was = Loom::Physics::FixedDeltaTime();

		Loom::Physics::SetFixedDeltaTime(1.0f / 60.0f);
		float seconds = 1.0f;

		CHECK(Loom::Physics::TakeSteps(seconds) == 4);
		CHECK(seconds <= Loom::Physics::FixedDeltaTime());

		Loom::Physics::SetFixedDeltaTime(1.0f / high_rate);
		seconds = 0.016f;

		CHECK(Loom::Physics::TakeSteps(seconds) >= 15);

		seconds = 1.0f;

		CHECK(Loom::Physics::TakeSteps(seconds) == 66);

		Loom::Physics::SetFixedDeltaTime(was);
	};

	#pragma region Falling and Resting

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a body falls under gravity, and a kinematic one does not")
	{
		Loom::Scene scene("falling");
		Pump();

		Loom::GameObject* object = Spawn(scene, "Falling", glm::vec3(0.0f));
		Loom::Rigidbody* falling = object->Attach<Loom::Rigidbody>();

		Loom::GameObject* held = Spawn(scene, "Held", glm::vec3(5.0f, 0.0f, 0.0f));
		Loom::Rigidbody* kinematic = held->Attach<Loom::Rigidbody>();
		kinematic->isKinematic = true;
		Pump();

		Run(scene, 1.0f);

		// Half g t squared over the second, give or take the step's own error.
		constexpr float STEPPING = 0.03f;

		CHECK(Position(*falling).y == doctest::Approx(-HALF * Gravity()).epsilon(STEPPING));
		CHECK(falling->velocity.y == doctest::Approx(-Gravity()).epsilon(CLOSE));

		CHECK(Position(*kinematic) == glm::vec3(5.0f, 0.0f, 0.0f));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a sphere comes to rest on a box, and a tumbling box on one of its faces")
	{
		Loom::Scene scene("resting");
		Pump();

		Floor(scene);

		Loom::Rigidbody* sphere = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, 3.0f, 0.0f));
		Loom::Rigidbody* box = Body<Loom::BoxCollider>(scene, glm::vec3(4.0f, 3.0f, 0.0f));
		scene.GetRoot().GetChildren().back()->transform.rotation = glm::vec3(20.0f, 30.0f, 40.0f);

		Run(scene, 4.0f);

		CHECK(Position(*sphere).y == doctest::Approx(HALF).epsilon(REST));
		CHECK(Position(*box).y == doctest::Approx(HALF).epsilon(REST));
		CHECK(glm::length(sphere->velocity) < STILL);
		CHECK(glm::length(box->velocity) < STILL);
		CHECK(box->IsSleeping());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a stack of boxes stands")
	{
		constexpr int HEIGHT = 5;

		Loom::Scene scene("stack");
		Pump();

		Floor(scene);

		std::vector<Loom::Rigidbody*> boxes{ };

		for (int i = 0; i < HEIGHT; i++)
			boxes.push_back(Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 0.5f + i * 1.01f, 0.0f)));

		Run(scene, 5.0f);

		const glm::vec3 top = Position(*boxes.back());
		// How far the top may have slid off the middle.
		constexpr float DRIFT = 0.05f;

		CHECK(top.y == doctest::Approx(HEIGHT - HALF).epsilon(REST));
		CHECK(std::abs(top.x) < DRIFT);
		CHECK(std::abs(top.z) < DRIFT);
	};

	#pragma endregion

	#pragma region Bouncing and Friction

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a bouncy ball bounces back nearly as high")
	{
		Loom::Scene scene("bounce");
		Pump();

		Floor(scene);

		constexpr float DROP = 3.0f;

		// The share of the drop it has to climb back, all but what the step
		// and the slop lose.
		constexpr float KEPT = 0.8f;

		Loom::Rigidbody* ball = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, DROP, 0.0f));
		ball->bounciness = 1.0f;

		float highest = 0.0f;
		bool bounced = false;

		for (int step = 0; step < 2 * SECOND; step++)
		{
			scene.Physics();

			bounced |= ball->velocity.y > 0.0f;

			if (bounced)
				highest = std::max(highest, Position(*ball).y);
		};

		CHECK(highest > DROP * KEPT);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "equal balls meeting head on trade velocities when perfectly bouncy")
	{
		Loom::Scene scene("head on");
		Pump();

		const glm::vec3 gravity = Loom::Physics::GetGravity();
		Loom::Physics::SetGravity(glm::vec3(0.0f));

		Loom::Rigidbody* moving = Body<Loom::SphereCollider>(scene, glm::vec3(-2.0f, 0.0f, 0.0f));
		Loom::Rigidbody* still = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, 0.0f, 0.0f));

		for (Loom::Rigidbody* body : { moving, still })
			body->bounciness = 1.0f;

		constexpr float SPEED = 3.0f;
		constexpr float TRADED = 0.07f;

		moving->velocity = glm::vec3(SPEED, 0.0f, 0.0f);

		Run(scene, 1.0f);

		Loom::Physics::SetGravity(gravity);

		CHECK(std::abs(moving->velocity.x) < SPEED * TRADED);
		CHECK(still->velocity.x == doctest::Approx(SPEED).epsilon(TRADED));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "friction stops a sliding box, and none lets it slide on")
	{
		Loom::Scene scene("sliding");
		Pump();

		Floor(scene);

		Loom::Rigidbody* rough = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 0.5f, 0.0f));
		Loom::Rigidbody* smooth = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 0.5f, 5.0f));
		smooth->friction = 0.0f;

		constexpr float SPEED = 5.0f;

		// Friction is applied once a step, so it stops a little off the sum.
		constexpr float STEPPING = 0.15f;

		for (Loom::Rigidbody* body : { rough, smooth })
			body->velocity = glm::vec3(SPEED, 0.0f, 0.0f);

		Run(scene, 2.0f);

		// v squared over twice the friction's deceleration.
		const float stoppingDistance = SPEED * SPEED * HALF / (rough->friction * Gravity());

		CHECK(glm::length(rough->velocity) < STILL);
		CHECK(Position(*rough).x == doctest::Approx(stoppingDistance).epsilon(STEPPING));
		CHECK(smooth->velocity.x == doctest::Approx(SPEED).epsilon(CLOSE));
	};

	#pragma endregion

	#pragma region Fast Bodies

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a fast small ball cannot pass through a thin box or a mesh between steps")
	{
		// Several times its own size, and the floor's thickness, every step.
		constexpr float FAST = 60.0f;
		constexpr float THIN = 0.1f;
		constexpr float SMALL = 0.1f;

		Loom::Scene scene("tunnelling");
		Pump();

		Loom::GameObject* slab = Spawn(scene, "Slab", glm::vec3(0.0f, -THIN * HALF, 0.0f));
		slab->Attach<Loom::BoxCollider>()->size = glm::vec3(FLOOR_SIZE, THIN, FLOOR_SIZE);

		Loom::GameObject* sheet = Spawn(scene, "Sheet", glm::vec3(FLOOR_SIZE, 0.0f, 0.0f));
		sheet->Attach<Loom::Mesh>()->m_vertices =
		{
			-10.0f, 0.0f, -10.0f,   10.0f, 0.0f, -10.0f,   10.0f, 0.0f, 10.0f,
			-10.0f, 0.0f, -10.0f,   10.0f, 0.0f,  10.0f,  -10.0f, 0.0f, 10.0f,
		};
		sheet->Attach<Loom::MeshCollider>();
		Pump();

		std::vector<Loom::Rigidbody*> balls{ };

		for (const glm::vec3& above : { glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(FLOOR_SIZE, 5.0f, 0.0f) })
		{
			Loom::SphereCollider* sphere = nullptr;
			Loom::Rigidbody* ball = Body<Loom::SphereCollider>(scene, above, &sphere);
			sphere->radius = SMALL;
			ball->velocity = glm::vec3(0.0f, -FAST, 0.0f);
			balls.push_back(ball);
		};

		Run(scene, 2.0f);

		for (Loom::Rigidbody* ball : balls)
			CHECK(Position(*ball).y == doctest::Approx(SMALL).epsilon(REST));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a ball sent suddenly fast at a thin slab stops on it however it got its speed")
	{
		// Two metres a step: twenty times the slab, ten times the ball across.
		constexpr float SUDDEN = 120.0f;
		constexpr float THIN = 0.1f;
		constexpr float SMALL = 0.1f;
		constexpr float ABOVE = 1.0f;

		enum Start { SET_WHILE_STILL, SET_BEFORE_FIRST_STEP, ADDED_WHILE_STILL, STARTS };

		for (int start = 0; start < STARTS; start++)
		{
			Loom::Scene scene("sudden");
			Pump();

			Loom::GameObject* slab = Spawn(scene, "Slab", glm::vec3(0.0f, -THIN * HALF, 0.0f));
			slab->Attach<Loom::BoxCollider>()->size = glm::vec3(FLOOR_SIZE, THIN, FLOOR_SIZE);

			Loom::SphereCollider* sphere = nullptr;
			Loom::Rigidbody* ball = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, ABOVE, 0.0f), &sphere);
			sphere->radius = SMALL;
			ball->useGravity = false;

			const glm::vec3 down(0.0f, -SUDDEN, 0.0f);

			if (start == SET_BEFORE_FIRST_STEP)
				ball->velocity = down;
			else
			{
				Run(scene, 0.5f);

				if (start == SET_WHILE_STILL)
					ball->velocity = down;
				else
					ball->AddForce(down, Loom::ForceMode::VelocityChange);
			};

			Run(scene, 1.0f);

			CAPTURE(start);
			CHECK(Position(*ball).y == doctest::Approx(SMALL).epsilon(REST));
		};
	};

	#pragma endregion

	#pragma region Contacts

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a kinematic body pushes others aside and is not pushed back")
	{
		Loom::Scene scene("pushing");
		Pump();

		Floor(scene);

		Loom::Rigidbody* pusher = Body<Loom::BoxCollider>(scene, glm::vec3(-2.0f, 0.5f, 0.0f));
		pusher->isKinematic = true;
		pusher->velocity = glm::vec3(2.0f, 0.0f, 0.0f);

		Loom::Rigidbody* pushed = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, 0.5f, 0.0f));

		Run(scene, 2.0f);

		CHECK(pusher->velocity == glm::vec3(2.0f, 0.0f, 0.0f));
		// Two seconds at two a second from -2; the ball ahead of the box's
		// face, by nearly its radius plus the box's half.
		constexpr float REACHED = 2.0f;
		constexpr float AHEAD = 0.9f;

		CHECK(Position(*pusher).x == doctest::Approx(REACHED).epsilon(CLOSE * 2.0f));
		CHECK(Position(*pushed).x > Position(*pusher).x + AHEAD);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "spheres and boxes come to rest on a mesh")
	{
		Loom::Scene scene("mesh ground");
		Pump();

		Loom::GameObject* ground = Spawn(scene, "Ground", glm::vec3(0.0f));
		ground->Attach<Loom::Mesh>()->m_vertices =
		{
			-10.0f, 0.0f, -10.0f,   10.0f, 0.0f, -10.0f,   10.0f, 0.0f, 10.0f,
			-10.0f, 0.0f, -10.0f,   10.0f, 0.0f,  10.0f,  -10.0f, 0.0f, 10.0f,
		};
		ground->Attach<Loom::MeshCollider>();
		Pump();

		Loom::Rigidbody* sphere = Body<Loom::SphereCollider>(scene, glm::vec3(1.0f, 2.0f, 1.0f));
		Loom::Rigidbody* box = Body<Loom::BoxCollider>(scene, glm::vec3(-3.0f, 2.0f, -2.0f));
		scene.GetRoot().GetChildren().back()->transform.rotation = glm::vec3(10.0f, 0.0f, 25.0f);

		Run(scene, 4.0f);

		CHECK(Position(*sphere).y == doctest::Approx(HALF).epsilon(REST));
		CHECK(Position(*box).y == doctest::Approx(HALF).epsilon(REST));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "both sides are told when a collision starts, goes on and ends, normals out of the other side")
	{
		Loom::Scene scene("callbacks");
		Pump();

		Floor(scene);
		Toucher* floorToucher = scene.GetRoot().GetChildren()[0]->Attach<Toucher>();

		Loom::Rigidbody* ball = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, 1.0f, 0.0f));
		Toucher* ballToucher = scene.GetRoot().GetChildren().back()->Attach<Toucher>();
		Pump();

		Run(scene, 1.0f);

		REQUIRE(ballToucher->Count("enter") == 1);
		CHECK(ballToucher->Count("stay") > 0);
		CHECK(floorToucher->Count("enter") == 1);

		const Loom::Collision& toBall = ballToucher->collisions.front();
		REQUIRE_FALSE(toBall.contacts.empty());
		CHECK(toBall.contacts[0].normal.y == doctest::Approx(1.0f).epsilon(CLOSE));
		CHECK(toBall.rigidbody == nullptr);
		CHECK(floorToucher->collisions.front().rigidbody == ball);
		CHECK(floorToucher->collisions.front().contacts[0].normal.y == doctest::Approx(-1.0f).epsilon(CLOSE));

		ball->AddForce(glm::vec3(0.0f, 10.0f, 0.0f), Loom::ForceMode::VelocityChange);
		Run(scene, 0.25f);

		CHECK(ballToucher->Count("exit") == 1);
		CHECK(floorToucher->Count("exit") == 1);
		CHECK(ballToucher->events.back() == "exit");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a body falls through a trigger, which is told it came and went")
	{
		Loom::Scene scene("trigger");
		Pump();

		Loom::GameObject* zone = Spawn(scene, "Zone", glm::vec3(0.0f));
		Loom::BoxCollider* trigger = zone->Attach<Loom::BoxCollider>();
		trigger->isTrigger = true;
		Toucher* zoneToucher = zone->Attach<Toucher>();
		Pump();

		Loom::Rigidbody* ball = Body<Loom::SphereCollider>(scene, glm::vec3(0.0f, 2.0f, 0.0f));

		Run(scene, 1.5f);

		CHECK(Position(*ball).y < -2.0f);
		CHECK(zoneToucher->Count("trigger enter") == 1);
		CHECK(zoneToucher->Count("trigger exit") == 1);
		CHECK(zoneToucher->Count("enter") == 0);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a trigger is told of every body that comes and goes while another rests on a floor, and after that floor has no collider left")
	{
		constexpr float ASIDE = FLOOR_SIZE * 2.0f;
		constexpr float PASSING = 1.5f;

		Loom::Scene scene("coming and going");
		Pump();

		Loom::GameObject* floor = Spawn(scene, "Floor", glm::vec3(0.0f, -0.5f, 0.0f));
		Loom::BoxCollider* ground = floor->Attach<Loom::BoxCollider>();
		ground->size = glm::vec3(FLOOR_SIZE, 1.0f, FLOOR_SIZE);
		Pump();

		Loom::Rigidbody* rester = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 0.5f, 0.0f));
		Toucher* resting = rester->GetGameObject()->Attach<Toucher>();
		Pump();

		Loom::GameObject* zone = Spawn(scene, "Zone", glm::vec3(ASIDE, 0.0f, 0.0f));
		zone->Attach<Loom::BoxCollider>()->isTrigger = true;
		Toucher* told = zone->Attach<Toucher>();
		Pump();

		for (size_t passed = 1; passed <= 2; passed++)
		{
			Body<Loom::SphereCollider>(scene, glm::vec3(ASIDE, 2.0f, 0.0f));
			Run(scene, PASSING);

			CHECK(told->Count("trigger enter") == passed);
			CHECK(told->Count("trigger exit") == passed);
		};

		CHECK(resting->Count("enter") == 1);
		CHECK(resting->Count("exit") == 0);

		floor->DetachComponent(ground);
		Pump();

		Body<Loom::SphereCollider>(scene, glm::vec3(ASIDE, 2.0f, 0.0f));
		Run(scene, PASSING);

		CHECK(told->Count("trigger enter") == 3);
		CHECK(told->Count("trigger exit") == 3);
		CHECK(Position(*rester).y < -1.0f);
	};

	#pragma endregion

	#pragma region Sleep

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a body at rest falls asleep and wakes when something lands on it")
	{
		Loom::Scene scene("sleeping");
		Pump();

		Floor(scene);

		Loom::Rigidbody* lower = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 0.5f, 0.0f));

		Run(scene, 2.0f);
		REQUIRE(lower->IsSleeping());

		Loom::Rigidbody* upper = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, 3.0f, 0.0f));
		bool woke = false;

		for (int step = 0; step < SECOND; step++)
		{
			scene.Physics();
			woke |= !lower->IsSleeping();
		};

		CHECK(woke);
		Run(scene, 3.0f);

		CHECK(Position(*upper).y == doctest::Approx(1.0f + HALF).epsilon(REST));
		CHECK(Position(*lower).y == doctest::Approx(HALF).epsilon(REST));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a sleeping body falls once what held it up is gone")
	{
		Loom::Scene scene("support gone");
		Pump();

		Floor(scene);
		Loom::GameObject* floor = scene.GetRoot().GetChildren()[0];

		Loom::Rigidbody* box = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, HALF, 0.0f));

		Run(scene, 2.0f);
		REQUIRE(box->IsSleeping());

		floor->SetDisabled(true);
		Run(scene, 1.0f);

		CHECK_FALSE(box->IsSleeping());
		CHECK(Position(*box).y < -1.0f);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a slow kinematic body wakes a sleeper it touches and pushes it along")
	{
		constexpr float SLOW = 0.3f;

		Loom::Scene scene("slow pusher");
		Pump();

		Floor(scene);

		Loom::Rigidbody* sleeper = Body<Loom::BoxCollider>(scene, glm::vec3(0.0f, HALF, 0.0f));

		Run(scene, 2.0f);
		REQUIRE(sleeper->IsSleeping());

		// Starting a little apart, so it has to close the gap first.
		constexpr float GAP = 0.1f;

		Loom::Rigidbody* pusher = Body<Loom::BoxCollider>(scene, glm::vec3(-1.0f - GAP, HALF, 0.0f));
		pusher->isKinematic = true;
		pusher->velocity = glm::vec3(SLOW, 0.0f, 0.0f);

		constexpr float PUSHING = 3.0f;

		Run(scene, PUSHING);

		// All it travelled but the gap it closed on its own.
		const float pushed = SLOW * PUSHING - GAP;

		CHECK(Position(*sleeper).x == doctest::Approx(pushed).epsilon(STILL));
		CHECK(Position(*sleeper).x > Position(*pusher).x + 1.0f - STILL);
	};

	#pragma endregion

	#pragma region Forces

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a body turned by its script past ninety degrees keeps the turn it was given")
	{
		Loom::Scene scene("turned by script");
		Pump();

		Loom::GameObject* object = Spawn(scene, "Turned", glm::vec3(0.0f));
		object->Attach<Loom::BoxCollider>();
		object->Attach<Loom::Rigidbody>()->isKinematic = true;
		Pump();

		const glm::vec3 turn(120.0f, 30.0f, 10.0f);
		object->transform.rotation = turn;

		Run(scene, 0.5f);

		CHECK(*object->transform.rotation == turn);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "forces and torques act in every mode as Unity's do")
	{
		constexpr float MASS = 2.0f;
		constexpr float PUSH = 4.0f;

		Loom::Scene scene("force modes");
		Pump();

		const glm::vec3 gravity = Loom::Physics::GetGravity();
		Loom::Physics::SetGravity(glm::vec3(0.0f));

		const float step = Loom::Physics::FixedDeltaTime();
		const glm::vec3 along(PUSH, 0.0f, 0.0f);
		const glm::vec3 about(0.0f, PUSH, 0.0f);

		// A solid ball of radius half a unit.
		const float inertia = SPHERE_INERTIA * MASS * HALF * HALF;

		struct Expected
		{
			Loom::ForceMode mode;
			float speed;
			float spin;
		};

		const Expected modes[] =
		{
			{ Loom::ForceMode::Force, PUSH / MASS * step, PUSH / inertia * step },
			{ Loom::ForceMode::Acceleration, PUSH * step, PUSH * step },
			{ Loom::ForceMode::Impulse, PUSH / MASS, PUSH / inertia },
			{ Loom::ForceMode::VelocityChange, PUSH, PUSH },
		};

		// Far enough apart that nothing touches.
		constexpr float APART = 10.0f;
		float offset = 0.0f;

		for (const Expected& expected : modes)
		{
			offset += APART;

			Loom::Rigidbody* pushed = Body<Loom::SphereCollider>(scene, glm::vec3(offset, 0.0f, 0.0f));
			Loom::Rigidbody* turned = Body<Loom::SphereCollider>(scene, glm::vec3(offset, 0.0f, APART));

			for (Loom::Rigidbody* body : { pushed, turned })
			{
				body->mass = MASS;
				body->angularDrag = 0.0f;
			};

			pushed->AddForce(along, expected.mode);
			turned->AddTorque(about, expected.mode);

			scene.Physics();

			CHECK(pushed->velocity.x == doctest::Approx(expected.speed).epsilon(CLOSE));
			CHECK(turned->angularVelocity.y == doctest::Approx(expected.spin).epsilon(CLOSE));
		};

		Loom::Physics::SetGravity(gravity);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an angular impulse turns a stretched, turned body about its own axes")
	{
		Loom::Scene scene("turned impulse");
		Pump();

		const glm::vec3 gravity = Loom::Physics::GetGravity();
		Loom::Physics::SetGravity(glm::vec3(0.0f));

		// Twice as long along its own X, which the turn about Y lays along
		// world -Z, so a twist about world Z turns it about its own X.
		Loom::GameObject* object = Spawn(scene, "Long", glm::vec3(0.0f));
		object->transform.scale = glm::vec3(2.0f, 1.0f, 1.0f);
		object->transform.rotation = glm::vec3(0.0f, 90.0f, 0.0f);
		object->Attach<Loom::BoxCollider>();
		Loom::Rigidbody* body = object->Attach<Loom::Rigidbody>();
		body->angularDrag = 0.0f;
		Pump();

		const float aboutOwnX = BOX_INERTIA * (HALF * HALF + HALF * HALF);

		body->AddTorque(glm::vec3(0.0f, 0.0f, 1.0f), Loom::ForceMode::Impulse);
		scene.Physics();

		Loom::Physics::SetGravity(gravity);

		CHECK(body->angularVelocity.z == doctest::Approx(1.0f / aboutOwnX).epsilon(CLOSE));
		CHECK(std::abs(body->angularVelocity.x) < CLOSE);
		CHECK(std::abs(body->angularVelocity.y) < CLOSE);
	};

	#pragma endregion

	#pragma region Parents

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a collider attached after its Rigidbody moves with it from the first step")
	{
		Loom::Scene scene("rigidbody first");
		Pump();

		const glm::vec3 gravity = Loom::Physics::GetGravity();
		Loom::Physics::SetGravity(glm::vec3(0.0f));

		// A rod along X; a body with no collider found would spin as a
		// small ball would, a dozen times faster.
		constexpr float LENGTH = 4.0f;
		constexpr float THICKNESS = 0.2f;

		Loom::GameObject* object = Spawn(scene, "Rod", glm::vec3(0.0f));
		Loom::Rigidbody* body = object->Attach<Loom::Rigidbody>();
		body->angularDrag = 0.0f;
		object->Attach<Loom::BoxCollider>()->size = glm::vec3(LENGTH, THICKNESS, THICKNESS);
		Pump();

		body->AddTorque(glm::vec3(0.0f, 1.0f, 0.0f), Loom::ForceMode::Impulse);
		scene.Physics();

		Loom::Physics::SetGravity(gravity);

		const float half = LENGTH * HALF;
		const float thin = THICKNESS * HALF;

		CHECK(body->angularVelocity.y == doctest::Approx(1.0f / (BOX_INERTIA * (half * half + thin * thin))).epsilon(CLOSE));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a body under a moved and turned parent lands where the world says, and a disabled one stays put")
	{
		Loom::Scene scene("parented");
		Pump();

		Floor(scene);

		Loom::GameObject* parent = Spawn(scene, "Parent", glm::vec3(3.0f, 2.0f, -1.0f));
		parent->transform.rotation = glm::vec3(0.0f, 45.0f, 0.0f);

		Loom::GameObject* child = Spawn(scene, "Child", glm::vec3(1.0f, 1.0f, 0.0f), parent);
		child->Attach<Loom::SphereCollider>();
		Loom::Rigidbody* body = child->Attach<Loom::Rigidbody>();

		Loom::GameObject* off = Spawn(scene, "Off", glm::vec3(-5.0f, 3.0f, 0.0f));
		off->Attach<Loom::Rigidbody>();
		off->SetDisabled(true);
		Pump();

		const glm::vec3 start = Position(*body);

		Run(scene, 3.0f);

		const glm::vec3 landed = Position(*body);
		CHECK(landed.y == doctest::Approx(HALF).epsilon(REST));
		CHECK(landed.x == doctest::Approx(start.x).epsilon(CLOSE));
		CHECK(landed.z == doctest::Approx(start.z).epsilon(CLOSE));

		CHECK(*off->transform.position == glm::vec3(-5.0f, 3.0f, 0.0f));
	};

	#pragma endregion

	#pragma region Threads

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a pile ends up the same however many threads share its steps")
	{
		// Enough for the solver to split them between several slabs, a layer
		// of a row by a row at a time.
		constexpr int COUNT = 300;
		constexpr int PER_ROW = 10;
		constexpr float SPACING = 1.2f;
		constexpr float FIRST_LAYER = 1.0f;
		constexpr float SECONDS = 3.0f;

		// Boxes and balls by turns; degrees between one body's turn about
		// each axis and the next's, so no two lie alike.
		constexpr int KINDS = 2;
		constexpr glm::vec3 TURN(37.0f, 74.0f, 111.0f);

		const auto pile =
			[&]()
			{
				Loom::Scene scene("pile");
				Pump();

				Floor(scene);

				std::vector<Loom::Rigidbody*> bodies{ };

				for (int i = 0; i < COUNT; i++)
				{
					const glm::vec3 position(
						(i % PER_ROW - PER_ROW * HALF) * SPACING,
						FIRST_LAYER + i / (PER_ROW * PER_ROW) * SPACING,
						(i / PER_ROW % PER_ROW - PER_ROW * HALF) * SPACING);

					Loom::GameObject* object = Spawn(scene, "Body", position);
					object->transform.rotation = TURN * (float)i;

					if (i % KINDS == 0)
						object->Attach<Loom::BoxCollider>();
					else
						object->Attach<Loom::SphereCollider>();

					bodies.push_back(object->Attach<Loom::Rigidbody>());
				};

				Pump();
				Run(scene, SECONDS);

				std::vector<glm::mat4> poses{ };

				for (const Loom::Rigidbody* body : bodies)
					poses.push_back(body->GetGameObject()->WorldMatrix());

				return poses;
			};

		Loom::Jobs::SetMostThreads(1);
		const std::vector<glm::mat4> alone = pile();

		Loom::Jobs::SetMostThreads(0);
		const std::vector<glm::mat4> shared = pile();

		CHECK(alone == shared);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a pile solved on the physics thread while the frame goes on ends up as one stepped whole")
	{
		constexpr int COUNT = 100;
		constexpr int PER_ROW = 5;
		constexpr float SPACING = 1.2f;
		constexpr float FIRST_LAYER = 1.0f;
		constexpr float SECONDS = 2.0f;

		const auto pile =
			[&](bool begun)
			{
				Loom::Scene scene("pile");
				Pump();

				Floor(scene);

				std::vector<Toucher*> touchers{ };
				std::vector<Loom::Rigidbody*> bodies{ };

				for (int i = 0; i < COUNT; i++)
				{
					const glm::vec3 position(
						(i % PER_ROW - PER_ROW * HALF) * SPACING,
						FIRST_LAYER + i / (PER_ROW * PER_ROW) * SPACING,
						(i / PER_ROW % PER_ROW - PER_ROW * HALF) * SPACING);

					Loom::GameObject* object = Spawn(scene, "Body", position);
					object->Attach<Loom::BoxCollider>();
					touchers.push_back(object->Attach<Toucher>());
					bodies.push_back(object->Attach<Loom::Rigidbody>());
				};

				Pump();

				for (int step = 0; step < (int)(SECONDS * SECOND); step++)
					if (begun)
					{
						scene.BeginPhysics();
						Pump();
					}
					else
						scene.Physics();

				std::vector<glm::mat4> poses{ };
				size_t told = 0;

				for (size_t i = 0; i < bodies.size(); i++)
				{
					poses.push_back(bodies[i]->GetGameObject()->WorldMatrix());
					told += touchers[i]->events.size();
				};

				return std::make_pair(poses, told);
			};

		const auto whole = pile(false);
		const auto begun = pile(true);

		CHECK(whole.first == begun.first);
		CHECK(whole.second == begun.second);
		CHECK(whole.second > 0);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a velocity or position set while a step is solved wins over the step's")
	{
		constexpr glm::vec3 SET_VELOCITY(3.0f, 0.0f, 0.0f);
		constexpr glm::vec3 SET_POSITION(2.0f, 5.0f, 0.0f);

		Loom::Scene scene("set");
		Pump();

		Floor(scene);
		Loom::Rigidbody* pushed = Body<Loom::SphereCollider>(scene, glm::vec3(-2.0f, 3.0f, 0.0f));
		Loom::Rigidbody* moved = Body<Loom::SphereCollider>(scene, glm::vec3(4.0f, 3.0f, 0.0f));

		scene.BeginPhysics();
		pushed->velocity = SET_VELOCITY;
		moved->GetGameObject()->transform.position = SET_POSITION;
		Pump();

		CHECK(pushed->velocity == SET_VELOCITY);
		CHECK(*moved->GetGameObject()->transform.position == SET_POSITION);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a collider resized while its step is solved lands the step first, as one stepped whole")
	{
		constexpr int COUNT = 9;
		constexpr int PER_ROW = 3;
		constexpr float SPACING = 3.0f;
		constexpr float DROP = 1.0f;
		constexpr float GROWN = 2.0f;

		// Beside the resized box, within its new size but past its old.
		constexpr glm::vec3 BESIDE(0.75f, 10.0f, 0.0f);
		constexpr glm::vec3 DOWN(0.0f, -1.0f, 0.0f);

		const auto drop =
			[&](bool begun)
			{
				Loom::Scene scene("resized");
				Pump();

				Floor(scene);

				std::vector<Toucher*> touchers{ };
				std::vector<Loom::Rigidbody*> bodies{ };
				Loom::BoxCollider* box = nullptr;

				for (int i = 0; i < COUNT; i++)
				{
					Loom::GameObject* object = Spawn(scene, "Body", glm::vec3(i % PER_ROW * SPACING, DROP, i / PER_ROW * SPACING));
					box = object->Attach<Loom::BoxCollider>();
					touchers.push_back(object->Attach<Toucher>());
					bodies.push_back(object->Attach<Loom::Rigidbody>());
				};

				Pump();

				// Landing as the last step is taken.
				for (int step = 0; step < (int)(SECOND * HALF); step++)
					scene.Physics();

				if (begun)
					scene.BeginPhysics();
				else
					scene.Physics();

				// Asked of it while the GUI is drawn, as an editor's raycast does.
				box->size = glm::vec3(GROWN);
				box->WorldBounds();
				Pump();

				std::vector<glm::mat4> poses{ };
				size_t told = 0;

				for (size_t i = 0; i < bodies.size(); i++)
				{
					poses.push_back(bodies[i]->GetGameObject()->WorldMatrix());
					told += touchers[i]->events.size();
				};

				Loom::RaycastHit hit;
				const bool grown = scene.Raycast({ Position(*bodies.back()) + BESIDE, DOWN }, hit) && hit.collider == box;

				return std::make_tuple(poses, told, grown);
			};

		const auto [wholePoses, wholeTold, wholeGrown] = drop(false);
		const auto [begunPoses, begunTold, begunGrown] = drop(true);

		CHECK(wholePoses == begunPoses);
		CHECK(wholeTold == begunTold);
		CHECK(wholeTold > 0);
		CHECK(wholeGrown);
		CHECK(begunGrown);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a scene deleted while its step is solved lets the step go")
	{
		Loom::Scene* scene = new Loom::Scene("deleted");
		Pump();

		Floor(*scene);
		Body<Loom::BoxCollider>(*scene, glm::vec3(0.0f, 1.0f, 0.0f));

		scene->BeginPhysics();
		delete scene;
		Pump();

		const std::vector<Loom::Scene*>& scenes = Loom::Scene::GetScenes();
		CHECK(std::find(scenes.begin(), scenes.end(), scene) == scenes.end());
	};

	#pragma endregion
};

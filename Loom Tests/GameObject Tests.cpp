#include "doctest.h"

#include "Test Support.h"

#include "Jobs.h"
#include "Scene.h"
#include "GameObject.h"

#include "glm/glm.hpp"

#include <algorithm>
#include <atomic>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using LoomTests::Pump;
using LoomTests::Probe;

#pragma region Helpers

namespace
{
	// Composed transforms hold to a tenth of LoomTests::EPSILON.
	constexpr float TRANSFORM_EPSILON = 1e-5f;

	// DetachComponent deletes what it removes, so this counter reports the detach.
	int detachCount = 0;

	struct DetachReporter final : Loom::Component<DetachReporter>
	{
		void OnDetach() override { detachCount++; };
		void OnUpdate() override { };
	};

	// While it lives, the engine counts as running, so deletes defer as they do in a frame.
	struct Running final
	{
		Running() : m_was(Loom::Engine::isRunning) { Loom::Engine::isRunning = true; };
		~Running() { Loom::Engine::isRunning = m_was; };

	private:
		const bool m_was;
	};

	// Which thread ran its OnUpdate last, and how often it ran.
	struct ThreadProbe final : Loom::Component<ThreadProbe>
	{
		void OnUpdate() override
		{
			thread = std::this_thread::get_id();
			updates++;
		};

		std::thread::id thread{ };
		int updates = 0;
	};

	struct Thrower final : Loom::Component<Thrower>
	{
		void OnUpdate() override { throw std::runtime_error("thrown in OnUpdate"); };
	};

	// Takes writes from any thread, one at a time. It keeps no put area, so
	// every character comes through here under the lock.
	struct SharedText final :
		public std::streambuf
	{
		std::string Text()
		{
			std::lock_guard lock(m_mutex);
			return m_text;
		};

	protected:
		int_type overflow(int_type c) override
		{
			if (!traits_type::eq_int_type(c, traits_type::eof()))
			{
				std::lock_guard lock(m_mutex);
				m_text += traits_type::to_char_type(c);
			};

			return traits_type::not_eof(c);
		};

		std::streamsize xsputn(const char* text, std::streamsize count) override
		{
			std::lock_guard lock(m_mutex);
			m_text.append(text, count);
			return count;
		};

	private:
		std::mutex m_mutex;
		std::string m_text;
	};

	// An object of its own with a ThreadProbe on it, set to thread.
	ThreadProbe* ProbeOn(Loom::Scene& scene, int thread)
	{
		Loom::GameObject* object = scene.AddChild("Probe");
		Pump();

		object->SetThreadID(thread);

		ThreadProbe* probe = object->Attach<ThreadProbe>();
		Pump();

		return probe;
	};

	// Between a Queuer on a lane and a Drainer on the caller's thread.
	struct Handoff final
	{
		std::atomic<bool> queued{ false };
		std::atomic<bool> drained{ false };
		bool ran = false;
		bool ranInUpdate = false;
	};

	// Queues a task, then holds its lane until the Drainer has drained.
	struct Queuer final : Loom::Component<Queuer>
	{
		void OnUpdate() override
		{
			Loom::Engine::QueueTask([handoff = handoff]() { handoff->ran = true; });

			handoff->queued = true;
			handoff->queued.notify_one();

			handoff->drained.wait(false);
		};

		Handoff* handoff = nullptr;
	};

	// Drains the task queue once the Queuer has queued.
	struct Drainer final : Loom::Component<Drainer>
	{
		void OnUpdate() override
		{
			handoff->queued.wait(false);

			Loom::Engine::DoTasks();
			handoff->ranInUpdate = handoff->ran;

			handoff->drained = true;
			handoff->drained.notify_one();
		};

		Handoff* handoff = nullptr;
	};

	// An object of its own with a T on it, set to thread and handed handoff.
	template <typename T>
	void HandOn(Loom::Scene& scene, int thread, Handoff& handoff)
	{
		Loom::GameObject* object = scene.AddChild("Hand");
		Pump();

		object->SetThreadID(thread);

		object->Attach<T>()->handoff = &handoff;
		Pump();
	};
};

#pragma endregion


TEST_SUITE("GameObject")
{
	#pragma region Components

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a scene root starts with no children and no components")
	{
		Loom::Scene scene("root shape");
		Pump();

		CHECK(scene.GetRoot().GetChildren().empty());
		CHECK(scene.GetRoot().GetComponents().empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Attach owns the component at once and defers running it")
	{
		Loom::Scene scene("attach");
		Pump();

		Probe<>* probe = scene.GetRoot().Attach<Probe<>>();

		REQUIRE(probe != nullptr);

		// On the object straight away, so anything looking for it finds it.
		CHECK(scene.GetRoot().GetComponents().size() == 1);
		CHECK(scene.GetRoot().GetComponent<Probe<>>() == probe);
		CHECK(probe->GetGameObject() == &scene.GetRoot());

		// What waits for the queue is the work that runs it.
		CHECK(probe->Count("attach") == 0);

		Pump();

		CHECK(probe->Count("attach") == 1);
		CHECK(scene.GetRoot().GetComponents().size() == 1);
	};

	// A script asking for a sibling made in the same pass must find it, not attach a second.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "components attached in the same frame are siblings")
	{
		Loom::Scene scene("siblings");
		Pump();

		Probe<'A'>* first = scene.GetRoot().Attach<Probe<'A'>>();
		Probe<'B'>* second = scene.GetRoot().Attach<Probe<'B'>>();

		CHECK(scene.GetRoot().GetComponent<Probe<'A'>>() == first);
		CHECK(scene.GetRoot().GetComponent<Probe<'B'>>() == second);

		Pump();

		CHECK(scene.GetRoot().GetComponents().size() == 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Attach calls OnAttach exactly once")
	{
		Loom::Scene scene("on attach");
		Pump();

		Probe<>* probe = scene.GetRoot().Attach<Probe<>>();
		Pump();
		Pump();

		CHECK(probe->Count("attach") == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Attach forwards constructor arguments to the component")
	{
		Loom::Scene scene("attach args");
		Pump();

		LoomTests::ConstructedComponent* made =
			scene.GetRoot().Attach<LoomTests::ConstructedComponent>(7, std::string("seven"));

		Pump();

		REQUIRE(made != nullptr);
		CHECK(made->number == 7);
		CHECK(made->text == "seven");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "GetComponent tells component types apart")
	{
		Loom::Scene scene("component lookup");
		Pump();

		Probe<'A'>* a = scene.GetRoot().Attach<Probe<'A'>>();
		Probe<'B'>* b = scene.GetRoot().Attach<Probe<'B'>>();
		Pump();

		CHECK(scene.GetRoot().GetComponent<Probe<'A'>>() == a);
		CHECK(scene.GetRoot().GetComponent<Probe<'B'>>() == b);
		CHECK(scene.GetRoot().GetComponent<Probe<'C'>>() == nullptr);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "GetComponent returns null when nothing is attached")
	{
		Loom::Scene scene("empty lookup");
		Pump();

		CHECK(scene.GetRoot().GetComponent<Probe<>>() == nullptr);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a component is only ticked on the callbacks it overrides")
	{
		Loom::Scene scene("selective registration");
		Pump();

		LoomTests::UpdateOnlyComponent* updater =
			scene.GetRoot().Attach<LoomTests::UpdateOnlyComponent>();
		Pump();

		scene.Render();
		CHECK(updater->updates == 0);

		scene.Update();
		CHECK(updater->updates == 1);

		scene.Update();
		CHECK(updater->updates == 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a component that overrides nothing is owned but never called")
	{
		Loom::Scene scene("inert component");
		Pump();

		LoomTests::InertComponent* inert = scene.GetRoot().Attach<LoomTests::InertComponent>();
		Pump();

		CHECK(scene.GetRoot().GetComponent<LoomTests::InertComponent>() == inert);

		scene.Update();
		scene.Render();
		scene.Physics();

		CHECK(true); // Ticking a component with no overrides must not reach into GL.
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "attaching a component counts as a change to the hierarchy at once")
	{
		Loom::Scene scene("attach counted");
		Pump();

		Loom::GameObject* holder = scene.AddChild("Holder");
		Pump();

		// What looks a component up once per change must look again before the next Pump.
		const unsigned long long before = Loom::GameObject::HierarchyChanges();
		holder->Attach<Probe<>>();

		CHECK(Loom::GameObject::HierarchyChanges() > before);
		Pump();
	};

	#pragma endregion

	#pragma region Hierarchy

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "AddChild builds a hierarchy")
	{
		Loom::Scene scene("hierarchy");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Child");

		// Like Attach, the parent does not own the child until the queue drains.
		CHECK(scene.GetRoot().GetChildren().empty());

		Pump();

		REQUIRE(scene.GetRoot().GetChildren().size() == 1);
		CHECK(scene.GetRoot().GetChildren()[0] == child);
		CHECK(child->GetName() == "Child");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "AddChild defaults the name")
	{
		Loom::Scene scene("default child name");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild();
		Pump();

		CHECK(child->GetName() == "New GameObject");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Update walks the whole hierarchy, not just the root")
	{
		Loom::Scene scene("deep update");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Child");
		Pump();

		Loom::GameObject* grandchild = child->AddChild("Grandchild");
		Pump();

		Probe<>* onRoot       = scene.GetRoot().Attach<Probe<>>();
		Probe<>* onChild      = child->Attach<Probe<>>();
		Probe<>* onGrandchild = grandchild->Attach<Probe<>>();
		Pump();

		scene.Update();

		CHECK(onRoot->Count("update")       == 1);
		CHECK(onChild->Count("update")      == 1);
		CHECK(onGrandchild->Count("update") == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Render reaches the hierarchy too")
	{
		Loom::Scene scene("deep render");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Child");
		Pump();

		Probe<>* probe = child->Attach<Probe<>>();
		Pump();

		scene.Render();

		CHECK(probe->Count("render") == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "disabling an object leaves it and everything under it out of the frame")
	{
		Loom::Scene scene("disabled");
		Pump();

		Loom::GameObject* disabled = scene.GetRoot().AddChild("Disabled");
		Loom::GameObject* enabled = scene.GetRoot().AddChild("Enabled");
		Pump();

		Loom::GameObject* under = disabled->AddChild("Under");
		Pump();

		Probe<>* onDisabled = disabled->Attach<Probe<>>();
		Probe<>* onUnder    = under->Attach<Probe<>>();
		Probe<>* onEnabled  = enabled->Attach<Probe<>>();
		Pump();

		disabled->SetDisabled(true);
		scene.Update();
		scene.Render();

		CHECK(onDisabled->Count("update") == 0);
		CHECK(onUnder->Count("update")    == 0);
		CHECK(onUnder->Count("render")    == 0);
		CHECK(onEnabled->Count("update")  == 1);
		CHECK(onEnabled->Count("render")  == 1);

		CHECK(scene.GetRoot().FindComponent<Probe<>>() == onEnabled);
		CHECK(scene.GetRoot().FindComponent<Probe<>>(true) == onDisabled);

		disabled->SetDisabled(false);
		scene.Update();
		scene.Render();

		CHECK(onUnder->Count("update") == 1);
		CHECK(onUnder->Count("render") == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Physics reaches the hierarchy too")
	{
		Loom::Scene scene("deep physics");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Child");
		Pump();

		Probe<>* probe = child->Attach<Probe<>>();
		Pump();

		scene.Physics();

		CHECK(probe->Count("physics") == 1);
	};

	#pragma endregion

	#pragma region Removal

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "RemoveChild detaches and deletes the child")
	{
		Loom::Scene scene("remove child");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Doomed");
		Pump();

		REQUIRE(scene.GetRoot().GetChildren().size() == 1);

		scene.GetRoot().RemoveChild(child);
		Pump();

		CHECK(scene.GetRoot().GetChildren().empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Destroy removes a child from its parent")
	{
		Loom::Scene scene("destroy child");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Doomed");
		Pump();

		REQUIRE(scene.GetRoot().GetChildren().size() == 1);

		child->Destroy();
		Pump();

		CHECK(scene.GetRoot().GetChildren().empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Destroy twice in one frame deletes the object once")
	{
		Loom::Scene scene("destroy twice");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Doomed");
		Loom::GameObject* survivor = scene.GetRoot().AddChild("Survivor");
		Pump();

		const size_t before = Loom::GameObject::GetObjectCount();

		child->Destroy();
		child->Destroy();
		Pump();

		CHECK(Loom::GameObject::GetObjectCount() == before - 1);
		CHECK(scene.GetRoot().GetChildren() == std::vector<Loom::GameObject*>{ survivor });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Destroying a parent and then its child in one frame deletes each once")
	{
		Loom::Scene scene("destroy parent then child");
		Pump();

		Loom::GameObject* parent = scene.GetRoot().AddChild("Parent");
		Pump();

		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		const size_t before = Loom::GameObject::GetObjectCount();

		parent->Destroy();
		child->Destroy();
		Pump();

		CHECK(Loom::GameObject::GetObjectCount() == before - 2);
		CHECK(scene.GetRoot().GetChildren().empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Destroy while the engine runs deletes the children and components it held")
	{
		Loom::Scene scene("destroy while running");
		Pump();

		Loom::GameObject* parent = scene.GetRoot().AddChild("Parent");
		Pump();

		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		const uint64_t component = parent->Attach<Probe<>>()->m_ID;
		const uint64_t childComponent = child->Attach<Probe<>>()->m_ID;
		const uint64_t childID = child->m_ID;
		Pump();

		const size_t before = Loom::GameObject::GetObjectCount();

		{
			const Running running;
			parent->Destroy();
			Pump();
		};

		CHECK(Loom::GameObject::GetObjectCount() == before - 2);
		CHECK(Loom::LoomObject::GetByID(childID) == nullptr);
		CHECK(Loom::LoomObject::GetByID(component) == nullptr);
		CHECK(Loom::LoomObject::GetByID(childComponent) == nullptr);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "RemoveChild leaves an object that is not its child alone")
	{
		Loom::Scene scene("remove a stranger");
		Pump();

		Loom::GameObject& root = scene.GetRoot();
		Loom::GameObject* a = root.AddChild("A");
		Loom::GameObject* b = root.AddChild("B");
		Pump();

		Loom::GameObject* grandchild = a->AddChild("Grandchild");
		Pump();

		root.RemoveChild(grandchild);
		Pump();

		CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ a, b });
		CHECK(a->GetChildren() == std::vector<Loom::GameObject*>{ grandchild });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "SetParent onto an object destroyed in the same frame goes with it")
	{
		Loom::Scene scene("set parent onto doomed");
		Pump();

		Loom::GameObject& root = scene.GetRoot();
		Loom::GameObject* doomed = root.AddChild("Doomed");
		Loom::GameObject* mover = root.AddChild("Mover");
		Pump();

		const size_t before = Loom::GameObject::GetObjectCount();

		doomed->Destroy();
		mover->SetParent(doomed);
		Pump();

		CHECK(root.GetChildren().empty());
		CHECK(Loom::GameObject::GetObjectCount() == before - 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an object destroyed and then moved in one frame is still deleted, from where it was moved to")
	{
		for (const bool again : { false, true })
		{
			Loom::Scene scene("destroy then move");
			Pump();

			Loom::GameObject& root = scene.GetRoot();
			Loom::GameObject* doomed = root.AddChild("Doomed");
			Loom::GameObject* holder = root.AddChild("Holder");
			Pump();

			const size_t before = Loom::GameObject::GetObjectCount();

			doomed->Destroy();
			doomed->SetParent(holder);

			if (again)
				doomed->Destroy();

			Pump();

			CHECK(Loom::GameObject::GetObjectCount() == before - 1);
			CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ holder });
			CHECK(holder->GetChildren().empty());
		};
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an object destroyed and then moved under another destroyed in one frame is deleted once, with it")
	{
		for (const bool parentMoves : { false, true })
		{
			Loom::Scene scene("destroy then move under destroyed");
			Pump();

			Loom::GameObject& root = scene.GetRoot();
			Loom::GameObject* doomed = root.AddChild("Doomed");
			Loom::GameObject* holder = root.AddChild("Holder");
			Pump();

			Loom::GameObject* mover = holder->AddChild("Mover");
			Pump();

			const size_t before = Loom::GameObject::GetObjectCount();
			const size_t gone = parentMoves ? 3 : 2;

			doomed->Destroy();
			mover->Destroy();

			if (parentMoves)
				holder->SetParent(doomed);
			else
				mover->SetParent(doomed);

			Pump();

			CHECK(Loom::GameObject::GetObjectCount() == before - gone);
		};
	};

	#pragma endregion

	#pragma region Reparenting

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "SetParent reorders siblings and moves between parents")
	{
		Loom::Scene scene("set parent");
		Pump();

		Loom::GameObject& root = scene.GetRoot();
		Loom::GameObject* a = root.AddChild("A");
		Loom::GameObject* b = root.AddChild("B");
		Loom::GameObject* c = root.AddChild("C");
		Pump();

		c->SetParent(&root, a);
		Pump();

		CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ c, a, b });

		c->SetParent(&root);
		Pump();

		CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ a, b, c });

		b->SetParent(a);
		Pump();

		CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ a, c });
		CHECK(a->GetChildren() == std::vector<Loom::GameObject*>{ b });
		CHECK(b->GetParent() == a);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "SetParent refuses a root, a cycle, and placing an object before itself")
	{
		Loom::Scene scene("set parent refusals");
		Pump();

		Loom::GameObject& root = scene.GetRoot();
		Loom::GameObject* a = root.AddChild("A");
		Loom::GameObject* b = root.AddChild("B");
		Pump();

		Loom::GameObject* grandchild = a->AddChild("Grandchild");
		Pump();

		root.SetParent(a);
		a->SetParent(grandchild);
		a->SetParent(a);
		a->SetParent(&root, a);
		Pump();

		CHECK(root.GetParent() == nullptr);
		CHECK(root.GetChildren() == std::vector<Loom::GameObject*>{ a, b });
		CHECK(a->GetChildren() == std::vector<Loom::GameObject*>{ grandchild });
	};

	// A scene's root has no parent to be removed from, so destroying it would
	// leave the scene without a hierarchy. The engine refuses instead.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Destroy refuses to delete a scene root")
	{
		Loom::Scene scene("destroy root");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Survivor");
		Pump();

		const LoomTests::Captured captured(std::cerr);

		scene.GetRoot().Destroy();
		Pump();

		CHECK(captured.Says("root"));
		CHECK(scene.GetRoot().GetChildren().size() == 1);
		CHECK(scene.GetRoot().GetChildren()[0] == child);
	};

	#pragma endregion

	#pragma region Detaching Components

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "DetachComponent removes one instance and calls OnDetach")
	{
		Loom::Scene scene("detach");
		Pump();

		detachCount = 0;

		DetachReporter* reporter = scene.GetRoot().Attach<DetachReporter>();
		Pump();

		REQUIRE(scene.GetRoot().GetComponents().size() == 1);

		scene.GetRoot().DetachComponent(reporter);
		Pump();

		CHECK(scene.GetRoot().GetComponents().empty());
		CHECK(scene.GetRoot().GetComponent<DetachReporter>() == nullptr);
		CHECK(detachCount == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a detached component stops being ticked")
	{
		Loom::Scene scene("detach stops updates");
		Pump();

		LoomTests::UpdateOnlyComponent* updater =
			scene.GetRoot().Attach<LoomTests::UpdateOnlyComponent>();
		Pump();

		scene.Update();
		REQUIRE(updater->updates == 1);

		scene.GetRoot().DetachComponent(updater);
		Pump();

		scene.Update();

		CHECK(scene.GetRoot().GetComponents().empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "DetachComponent ignores null")
	{
		Loom::Scene scene("detach null");
		Pump();

		scene.GetRoot().Attach<Probe<>>();
		Pump();

		scene.GetRoot().DetachComponent(nullptr);
		Pump();

		CHECK(scene.GetRoot().GetComponents().size() == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "DetachComponent ignores a component owned by someone else")
	{
		Loom::Scene scene("detach foreign");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Owner");
		Pump();

		detachCount = 0;

		DetachReporter* onChild = child->Attach<DetachReporter>();
		Pump();

		scene.GetRoot().DetachComponent(onChild);
		Pump();

		CHECK(child->GetComponents().size() == 1);
		CHECK(detachCount == 0);
	};

	#pragma endregion

	#pragma region Threads

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "SetThreadID carries down to the children that inherit it")
	{
		constexpr int ROOT_THREAD = 2;
		constexpr int OWN_THREAD = 3;

		Loom::Scene scene("thread ids");
		Pump();

		Loom::GameObject* inheriting = scene.GetRoot().AddChild("Inheriting");
		Loom::GameObject* independent = scene.GetRoot().AddChild("Independent");
		Pump();

		inheriting->SetInheritThreadID(true);
		independent->SetThreadID(OWN_THREAD);

		scene.GetRoot().SetThreadID(ROOT_THREAD);

		CHECK(inheriting->GetThreadID() == ROOT_THREAD);
		CHECK(independent->GetThreadID() == OWN_THREAD);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "turning inheritance on takes the parent's thread at once")
	{
		constexpr int ROOT_THREAD = 2;
		constexpr int OWN_THREAD = 3;

		Loom::Scene scene("inherit");
		Pump();

		Loom::GameObject* child = scene.GetRoot().AddChild("Child");
		Pump();

		scene.GetRoot().SetThreadID(ROOT_THREAD);
		child->SetThreadID(OWN_THREAD);

		child->SetInheritThreadID(true);

		CHECK(child->InheritsThreadID());
		CHECK(child->GetThreadID() == ROOT_THREAD);
	};

	#pragma endregion

	#pragma region Serialization and Transforms

	// Scenes saved before the transform existed number the thread fields 0 and
	// 1, so the transform has to come after them, and disabling after that.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the transform is serialized after the thread fields, and disabling last")
	{
		constexpr size_t THREAD_FIELDS = 2;
		constexpr size_t TRANSFORM_FIELDS = 3;
		constexpr size_t DISABLED_FIELD = THREAD_FIELDS + TRANSFORM_FIELDS;

		Loom::Scene scene("transform fields");
		Pump();

		Loom::GameObject& root = scene.GetRoot();
		const std::vector<Loom::SerializedField>& fields = root.GetFields();

		REQUIRE(fields.size() == DISABLED_FIELD + 1);

		CHECK(fields[0].type == Loom::FieldType::Int);
		CHECK(fields[1].type == Loom::FieldType::Bool);

		for (size_t i = THREAD_FIELDS; i < DISABLED_FIELD; i++)
			CHECK(fields[i].type == Loom::FieldType::Vec3);

		CHECK(fields[THREAD_FIELDS].data == &root.transform.position->x);
		CHECK(fields[DISABLED_FIELD].type == Loom::FieldType::Bool);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a GameObject is a LoomObject with its own ID and name")
	{
		Loom::Scene scene("identity");
		Pump();

		Loom::GameObject* first  = scene.GetRoot().AddChild("First");
		Loom::GameObject* second = scene.GetRoot().AddChild("Second");
		Pump();

		CHECK(first->m_ID != second->m_ID);
		CHECK(first->NameAndID() == "First (ID: " + std::to_string(first->m_ID) + ')');
		CHECK(scene.GetRoot().GetName() == "Root");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a fresh GameObject's transform is the identity")
	{
		Loom::Scene scene("identity");
		Loom::GameObject* object = scene.AddChild("Object");
		Pump();

		CHECK(object->WorldMatrix() == glm::mat4(1.0f));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a transform scales, then rotates, then translates")
	{
		Loom::Scene scene("local");
		Loom::GameObject* object = scene.AddChild("Object");
		Pump();

		object->transform.position = glm::vec3(1.0f, 2.0f, 3.0f);
		object->transform.rotation = glm::vec3(0.0f, 90.0f, 0.0f);
		object->transform.scale = glm::vec3(2.0f, 2.0f, 2.0f);

		// +X, doubled, turned a quarter about Y to -Z, then moved.
		const glm::vec4 moved = object->WorldMatrix() * glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);

		CHECK(moved.x == doctest::Approx(1.0f).epsilon(TRANSFORM_EPSILON));
		CHECK(moved.y == doctest::Approx(2.0f).epsilon(TRANSFORM_EPSILON));
		CHECK(moved.z == doctest::Approx(1.0f).epsilon(TRANSFORM_EPSILON));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "rotation applies X before Y")
	{
		Loom::Scene scene("rotation order");
		Loom::GameObject* object = scene.AddChild("Object");
		Pump();

		object->transform.rotation = glm::vec3(90.0f, 90.0f, 0.0f);

		// X turns +Z to -Y, which Y leaves alone. Y first would give +X.
		const glm::vec4 turned = object->WorldMatrix() * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);

		CHECK(turned.x == doctest::Approx(0.0f).epsilon(TRANSFORM_EPSILON));
		CHECK(turned.y == doctest::Approx(-1.0f).epsilon(TRANSFORM_EPSILON));
		CHECK(turned.z == doctest::Approx(0.0f).epsilon(TRANSFORM_EPSILON));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a child's transform is relative to its parent")
	{
		Loom::Scene scene("hierarchy transform");
		Loom::GameObject* parent = scene.AddChild("Parent");
		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		parent->transform.position = glm::vec3(5.0f, 0.0f, 0.0f);
		child->transform.position = glm::vec3(0.0f, 1.0f, 0.0f);

		const glm::vec4 origin = child->WorldMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

		CHECK(origin == glm::vec4(5.0f, 1.0f, 0.0f, 1.0f));
	};

	#pragma endregion

	#pragma region Lanes

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "each object updates on the thread its thread ID names, 0 on the caller's")
	{
		constexpr int ROUNDS = 3;

		Loom::Scene scene("threads");
		Pump();

		ThreadProbe* onCaller = ProbeOn(scene, 0);
		ThreadProbe* onFirst = ProbeOn(scene, 1);
		ThreadProbe* onSecond = ProbeOn(scene, 2);
		ThreadProbe* alsoOnFirst = ProbeOn(scene, 1);

		scene.Update();

		const std::thread::id first = onFirst->thread;

		for (int round = 1; round < ROUNDS; round++)
			scene.Update();

		const std::thread::id caller = std::this_thread::get_id();

		CHECK(onCaller->thread == caller);
		CHECK(onFirst->thread != caller);
		CHECK(onSecond->thread != caller);
		CHECK(onFirst->thread != onSecond->thread);
		CHECK(alsoOnFirst->thread == onFirst->thread);
		CHECK(onFirst->thread == first);

		for (const ThreadProbe* probe : { onCaller, onFirst, onSecond, alsoOnFirst })
			CHECK(probe->updates == ROUNDS);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "thread IDs past the lanes there are wrap round to share them")
	{
		// Far enough past the lanes to wrap more than once.
		constexpr int WRAPS = 3;

		const int lanes = (int)Loom::Jobs::Cores();

		Loom::Scene scene("wrapped");
		Pump();

		ThreadProbe* onFirst = ProbeOn(scene, 1);
		ThreadProbe* wrapped = ProbeOn(scene, lanes + 1);
		ThreadProbe* farOut = ProbeOn(scene, lanes * WRAPS + 1);

		scene.Update();

		CHECK(onFirst->thread != std::this_thread::get_id());
		CHECK(wrapped->thread == onFirst->thread);
		CHECK(farOut->thread == onFirst->thread);

		for (const ThreadProbe* probe : { onFirst, wrapped, farOut })
			CHECK(probe->updates == 1);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an OnUpdate that throws, on the caller or on a lane, is logged once on a line of its own and the rest still update")
	{
		constexpr int updates = 2;
		constexpr size_t throwers = 2;

		Loom::Scene scene("throwing");
		Pump();

		for (const int thread : { 0, 1 })
		{
			Loom::GameObject* object = scene.AddChild("Thrower");
			Pump();

			object->SetThreadID(thread);
			object->Attach<Thrower>();
			Pump();
		};

		ThreadProbe* onCaller = ProbeOn(scene, 0);
		ThreadProbe* onLane = ProbeOn(scene, 1);

		SharedText captured;
		std::streambuf* const previous = std::cerr.rdbuf(&captured);

		for (int update = 0; update < updates; update++)
			CHECK_NOTHROW(scene.Update());

		std::cerr.rdbuf(previous);

		CHECK(onCaller->updates == updates);
		CHECK(onLane->updates == updates);

		const std::string log = captured.Text();
		const std::string thrown = "thrown in OnUpdate\n";
		size_t reported = 0;

		for (size_t at = log.find(thrown); at != std::string::npos; at = log.find(thrown, at + 1))
			reported++;

		CHECK(reported == throwers);
		CHECK((size_t)std::count(log.begin(), log.end(), '\n') == throwers);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the caller's thread drains the task queue only once the lanes are done")
	{
		Loom::Scene scene("drained");
		Pump();

		Handoff handoff;
		HandOn<Drainer>(scene, 0, handoff);
		HandOn<Queuer>(scene, 1, handoff);

		scene.Update();

		CHECK_FALSE(handoff.ranInUpdate);

		Pump();

		CHECK(handoff.ran);
	};
#endif

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an unprocessed object's own components are not updated or drawn, and its children go by theirs")
	{
		Loom::Scene scene("unprocessed");
		Pump();

		Loom::GameObject* parent = scene.AddChild("Parent");
		Pump();

		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		Probe<>* skipped = parent->Attach<Probe<>>();
		Probe<>* kept = child->Attach<Probe<>>();
		Pump();

		child->SetInheritThreadID(false);
		parent->SetThreadID(Loom::GameObject::Unprocessed);

		scene.Update();
		scene.Render();

		CHECK(skipped->Count("update") == 0);
		CHECK(skipped->Count("render") == 0);
		CHECK(kept->Count("update") == 1);
		CHECK(kept->Count("render") == 1);
	};

	#pragma endregion

	#pragma region Walks Kept Between Frames

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a frame after the hierarchy changed reaches what was attached, added and moved, and nothing detached or destroyed")
	{
		Loom::Scene scene("kept walk");
		Pump();

		Loom::GameObject* parent = scene.AddChild("Parent");
		Loom::GameObject* empty = scene.AddChild("Empty");
		Pump();

		Probe<>* first = parent->Attach<Probe<>>();
		Pump();

		const auto frame = [&scene]()
		{
			scene.Update();
			scene.Physics();
		};

		const auto ran = [](const auto& probe, size_t frames)
		{
			return probe.Count("update") == frames && probe.Count("fixed") == frames && probe.Count("physics") == frames;
		};

		frame();

		REQUIRE(ran(*first, 1));

		SUBCASE("a component attached to an object that had none")
		{
			Probe<>* late = empty->Attach<Probe<>>();
			Pump();
			frame();

			CHECK(ran(*late, 1));
			CHECK(ran(*first, 2));
		};

		SUBCASE("a child added under an object that had nothing")
		{
			Loom::GameObject* child = empty->AddChild("Child");
			Pump();

			Probe<>* late = child->Attach<Probe<>>();
			Pump();
			frame();

			CHECK(ran(*late, 1));
			CHECK(ran(*first, 2));
		};

		SUBCASE("an object moved under a disabled one, and out again")
		{
			empty->SetDisabled(true);
			parent->SetParent(empty);
			Pump();
			frame();

			CHECK(ran(*first, 1));

			parent->SetParent(&scene.GetRoot());
			Pump();
			frame();

			CHECK(ran(*first, 2));
		};

		SUBCASE("a component detached")
		{
			Probe<(char)81>* other = parent->Attach<Probe<(char)81>>();
			Pump();
			frame();

			parent->DetachComponent(first);
			Pump();
			frame();

			CHECK(ran(*other, 2));
			CHECK(parent->GetComponents().size() == 1);
		};

		SUBCASE("an object destroyed, with one under it")
		{
			Probe<>* kept = empty->Attach<Probe<>>();
			Loom::GameObject* under = parent->AddChild("Under");
			Pump();

			under->Attach<Probe<>>();
			Pump();
			frame();

			parent->Destroy();
			Pump();
			frame();

			CHECK(ran(*kept, 2));
			CHECK(scene.GetRoot().GetChildren().size() == 1);
		};
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an object disabled between frames, with nothing else changed, is left out at once and back in once it is not, and one left unprocessed keeps only its physics")
	{
		Loom::Scene scene("kept walk switched");
		Pump();

		Loom::GameObject* parent = scene.AddChild("Parent");
		Pump();

		Loom::GameObject* child = parent->AddChild("Child");
		Pump();

		Probe<>* onParent = parent->Attach<Probe<>>();
		Probe<>* onChild = child->Attach<Probe<>>();
		Pump();

		const auto frame = [&scene]()
		{
			scene.Update();
			scene.Physics();
		};

		const auto ran = [](const Probe<>& probe, size_t frames)
		{
			return probe.Count("update") == frames && probe.Count("fixed") == frames && probe.Count("physics") == frames;
		};

		frame();

		REQUIRE(ran(*onParent, 1));
		REQUIRE(ran(*onChild, 1));

		parent->SetDisabled(true);
		frame();

		CHECK(ran(*onParent, 1));
		CHECK(ran(*onChild, 1));

		parent->SetDisabled(false);
		frame();

		CHECK(ran(*onParent, 2));
		CHECK(ran(*onChild, 2));

		child->SetInheritThreadID(false);
		parent->SetThreadID(Loom::GameObject::Unprocessed);
		frame();

		CHECK(onParent->Count("update") == 2);
		CHECK(onParent->Count("fixed") == 2);
		CHECK(onParent->Count("physics") == 3);
		CHECK(ran(*onChild, 3));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the fixed updates of a step run down the hierarchy, each object before those under it, whichever was attached first")
	{
		struct Namer final : Loom::Component<Namer>
		{
			void OnFixedUpdate() override { order->push_back(m_gameObject->GetName()); };

			std::vector<std::string>* order = nullptr;
		};

		Loom::Scene scene("kept walk order");
		Pump();

		Loom::GameObject* first = scene.AddChild("First");
		Loom::GameObject* second = scene.AddChild("Second");
		Pump();

		Loom::GameObject* under = first->AddChild("Under");
		Pump();

		std::vector<std::string> order;

		for (Loom::GameObject* object : { second, under, first })
			object->Attach<Namer>()->order = &order;

		Pump();

		for (int step = 0; step < 2; step++)
		{
			order.clear();
			scene.Physics();

			CHECK(order == std::vector<std::string>{ "First", "Under", "Second" });
		};
	};

	#pragma endregion
};

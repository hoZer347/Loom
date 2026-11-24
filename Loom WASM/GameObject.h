#pragma once

#include "Loom API.h"

#include "Engine.h"
#include "Component.h"
#include "LoomObject.h"
#include "Transform.h"

#include "glm/glm.hpp"

#include <cstring>
#include <string>
#include <atomic>
#include <vector>

#include <typeinfo>
#include <type_traits>


namespace Loom
{
	struct Mesh;
	struct Sprite;

	#pragma region Override Traits

	// Trait to detect if a method exists and matches a given signature
	template <typename T, typename Ret, typename... Args>
	struct has_method {
		template <typename U>
		static auto test(U*) -> decltype(std::is_same_v<decltype(&U::OnAttach), Ret(U::*)(Args...)>, std::true_type{});

		template <typename>
		static std::false_type test(...);

		static constexpr bool value = decltype(test<T>(nullptr))::value;
	};

	// Detect override of OnAttach
	template <typename T>
	struct overrides_on_attach
		: std::integral_constant<bool,
		has_method<T, void>::value &&
		!std::is_same_v<decltype(&T::OnAttach), decltype(&ComponentBase::OnAttach)>> { };

	// Detect override of OnRender
	template <typename T>
	struct overrides_on_render
		: std::integral_constant<bool,
		has_method<T, void>::value &&
		!std::is_same_v<decltype(&T::OnRender), decltype(&ComponentBase::OnRender)>> { };

	// Detect override of OnUpdate
	template <typename T>
	struct overrides_on_update
		: std::integral_constant<bool,
		has_method<T, void>::value &&
		!std::is_same_v<decltype(&T::OnUpdate), decltype(&ComponentBase::OnUpdate)>> { };

	// Detect override of OnPhysics
	template <typename T>
	struct overrides_on_physics
		: std::integral_constant<bool,
		has_method<T, void>::value &&
		!std::is_same_v<decltype(&T::OnPhysics), decltype(&ComponentBase::OnPhysics)>> { };

	// Detect override of OnFixedUpdate
	template <typename T>
	struct overrides_on_fixed_update
		: std::integral_constant<bool,
		has_method<T, void>::value &&
		!std::is_same_v<decltype(&T::OnFixedUpdate), decltype(&ComponentBase::OnFixedUpdate)>> { };

	// Detect override of any collision or trigger callback
	template <typename T>
	struct overrides_contacts
		: std::integral_constant<bool,
		!std::is_same_v<decltype(&T::OnCollisionEnter), decltype(&ComponentBase::OnCollisionEnter)> ||
		!std::is_same_v<decltype(&T::OnCollisionStay), decltype(&ComponentBase::OnCollisionStay)> ||
		!std::is_same_v<decltype(&T::OnCollisionExit), decltype(&ComponentBase::OnCollisionExit)> ||
		!std::is_same_v<decltype(&T::OnTriggerEnter), decltype(&ComponentBase::OnTriggerEnter)> ||
		!std::is_same_v<decltype(&T::OnTriggerStay), decltype(&ComponentBase::OnTriggerStay)> ||
		!std::is_same_v<decltype(&T::OnTriggerExit), decltype(&ComponentBase::OnTriggerExit)>> { };

	// TODO: Turn the above templates into a macro

	#pragma endregion

	struct LOOM_API GameObject final :
		public LoomObject
	{
		#pragma region Components

		template <typename T>
		T* Attach(auto&&... args)
		{
			static_assert(AComponent<T>, "Must be a component");

			T* component = new T(args...);

			// The type name is Component<T>'s doing; what Attach adds is the owner.
			((ComponentBase*)component)->m_gameObject = this;
			((ComponentBase*)component)->m_hearsContacts = overrides_contacts<T>::value;

			// On the object immediately, so GetComponent finds it. Two components
			// attached in the same frame - by a scene load, or by one component's
			// OnAttach reaching for another - are siblings as soon as they exist,
			// not a frame later.
			m_components.emplace_back(component);
			hierarchy_changes++;
			m_componentChanges++;
			Touch();

			// What has to wait is the work that runs them: the update and render
			// lists are walked mid-frame, and OnAttach expects the rest of the
			// object to be there.
			Engine::QueueTask(
				[this, component]()
				{
					if constexpr (overrides_on_update<T>::value)
						m_updateables.emplace_back(component);

					if constexpr (overrides_on_render<T>::value)
						m_renderables.emplace_back(component);

					if constexpr (overrides_on_physics<T>::value)
						m_physicsables.emplace_back(component);

					if constexpr (overrides_on_fixed_update<T>::value)
						m_fixedUpdateables.emplace_back(component);

					if constexpr (std::is_same_v<T, Mesh> || std::is_same_v<T, Sprite>)
						m_casters.push_back({ component, std::is_same_v<T, Sprite> });

					if constexpr (std::is_same_v<T, Mesh>)
						m_meshes.push_back(component);

					if constexpr (overrides_on_attach<T>::value)
						component->OnAttach();

					hierarchy_changes++;
					m_componentChanges++;
				});

			return component;
		};

		template <typename T>
		[[nodiscard]] T* GetComponent()
		{
			static_assert(AComponent<T> || AComponentFamily<T>, "Must be a component");

			// A family's abstract base, such as Collider, finds any of its members.
			if constexpr (std::is_abstract_v<T>)
			{
				for (auto& component : m_components)
					if (T* found = dynamic_cast<T*>(component))
						return found;
			}
			else
			{
				// Compared by value, not by pointer: a script library carries its own
				// copy of the type name, so the addresses differ across the module
				// boundary even though the type is the same one.
				for (auto& component : m_components)
					if (strcmp(component->m_type_name, typeid(T).name()) == 0)
						return (T*)component;
			};

			return nullptr;
		};

		// Depth first, the first T on this object or anywhere under it, passing
		// over disabled objects unless asked not to.
		template <typename T>
		[[nodiscard]] T* FindComponent(bool include_disabled = false)
		{
			if (m_disabled && !include_disabled)
				return nullptr;

			if (T* found = GetComponent<T>())
				return found;

			for (GameObject* child : m_children)
				if (T* found = child->FindComponent<T>(include_disabled))
					return found;

			return nullptr;
		};

		// Removes one component instance. By instance rather than by type: a
		// GameObject is free to carry two of the same kind.
		void DetachComponent(ComponentBase* component);

		// Puts the components in the order given, those it does not name after
		// them as they were.
		void OrderComponents(const std::vector<ComponentBase*>& order);

		#pragma endregion

		#pragma region Hierarchy

		// Read-only views of the hierarchy, for tooling that draws it (the editor).
		const std::vector<GameObject*>& GetChildren() const { return m_children; };
		const std::vector<ComponentBase*>& GetComponents() const { return m_components; };

		// A Mesh or a Sprite: what a Light draws into its shadow map.
		struct Caster
		{
			ComponentBase* component;
			bool sprite;
		};

		// Its casters in the order they were attached, listed as they attach
		// so the shadow pass does not look through every component for them.
		const std::vector<Caster>& GetCasters() const { return m_casters; };

		// Its Meshes in the order they were attached.
		const std::vector<Mesh*>& GetMeshes() const { return m_meshes; };

		// Whether a pass has anything of its own components to draw.
		bool Draws() const { return m_threadID != Unprocessed && !m_renderables.empty(); };

		// Whether all it draws, or all that casts a shadow, are its Meshes, so
		// a pass that can batch those has no other component of it to run.
		bool DrawsOnlyMeshes() const { return m_renderables.size() == m_meshes.size(); };
		bool CastsOnlyMeshes() const { return m_casters.size() == m_meshes.size(); };

		// Counts every component attached to or detached from this object, so
		// a cache of one of them looks again only when its own object changed.
		unsigned long long ComponentChanges() const { return m_componentChanges; };

		GameObject* GetParent() const { return parent; };

		// Where it is among its parent's children, or their count when it is
		// not among them yet. Looked for outward from where it was put or last
		// found, so it costs as much as it has moved since.
		size_t GetSiblingIndex() const;

		// Deletes gameObject once the queue reaches it, wherever it has been
		// moved to by then. Does nothing when it is not this object's child, or
		// it or what it is under is already on its way out.
		void RemoveChild(GameObject* gameObject);

		void Destroy();

		GameObject* AddChild(const std::string& name = "New GameObject");

		// Moves this object under parent, in front of before, or last when before
		// is null or not one of parent's children. Deferred like AddChild, and
		// ignored for a root, a move that would put an object under itself, or
		// placing it before itself.
		void SetParent(GameObject* parent, const GameObject* before = nullptr);

		static size_t GetObjectCount() { return num_objects.load(); };

		// Counts every child added, removed or moved and every component
		// attached or detached, so a cache of what is under an object can tell
		// when to look again.
		static unsigned long long HierarchyChanges() { return hierarchy_changes.load(); };

		#pragma endregion

		#pragma region Processing

		// The thread whose turn runs the object's OnUpdate: 0 is the thread
		// updating the scenes, the main one, and each above a Lane of its own
		// running beside it, as many as Jobs::Cores, past which they wrap
		// round to share them. Unprocessed leaves its own components out of
		// updates and rendering, while its children go by theirs. Physics
		// takes in every object, so the colliders are all there to hit.
		// An OnUpdate on a lane changes only its own thread's objects, and
		// what it makes, such as a prefab instantiated, is linked in when the
		// main thread next runs Engine::DoTasks.
		int GetThreadID() const { return m_threadID; };
		void SetThreadID(int thread_id);

		static constexpr int Unprocessed = -1;

		bool InheritsThreadID() const { return m_inherit_thread_id; };
		void SetInheritThreadID(bool inherit);

		// A disabled object and everything under it is left out of updates,
		// rendering, physics and FindComponent, so its cameras and lights go
		// dark with it.
		bool IsDisabled() const { return m_disabled; };
		void SetDisabled(bool disabled) { m_disabled = disabled; };

		// A hidden object and everything under it is left out of rendering and
		// of casting shadows, while its scripts and physics carry on. Not saved,
		// for whatever hides it to set again.
		bool IsHidden() const { return m_hidden; };
		void SetHidden(bool hidden) { m_hidden = hidden; };

		#pragma endregion

		#pragma region Transform

		// Scale, then rotation, then translation, relative to the parent.
		[[nodiscard]] glm::mat4 LocalMatrix() const;

		// Every ancestor's local matrix applied over this one's.
		[[nodiscard]] glm::mat4 WorldMatrix() const;

		// The same from its parent's world matrix, for a walk down the tree
		// that has it already.
		[[nodiscard]] glm::mat4 WorldMatrix(const glm::mat4& above) const;

		// The world matrix to draw with. While Scene::Render calls this
		// GameObject's OnRender it is the one that walk worked out from the
		// parent's on its way down, so drawing costs each GameObject one.
		[[nodiscard]] glm::mat4 DrawnMatrix() const;

		#pragma endregion

	protected:
		friend struct Scene;
		friend struct Engine;

		#pragma region Lifetime

		GameObject(GameObject* parent, const std::string& name, const int& thread_id);

		virtual ~GameObject();

		#pragma endregion

		#pragma region Counters

		static inline std::atomic<size_t> num_objects = 0;
		static inline std::atomic<unsigned long long> hierarchy_changes = 0;
		static inline std::atomic<size_t> id_counter = 0;

		#pragma endregion

		#pragma region Serialized Fields

		Serial<int> m_threadID;
		Serial<bool> m_inherit_thread_id;

	public:
		// After the thread fields, since a field is its position in the scene
		// file and scenes saved before it existed number those first.
		Transform transform;

	protected:
		// Last for the same reason.
		Serial<bool> m_disabled;

		#pragma endregion

		#pragma region Contents

		bool m_hidden = false;

		std::vector<GameObject*>	m_children{ };
		std::vector<ComponentBase*> m_components{ };
		std::vector<ComponentBase*> m_updateables{ };
		std::vector<ComponentBase*> m_renderables{ };
		std::vector<ComponentBase*> m_physicsables{ };
		std::vector<ComponentBase*> m_fixedUpdateables{ };
		std::vector<Caster> m_casters{ };
		std::vector<Mesh*> m_meshes{ };
		unsigned long long m_componentChanges = 0;

		#pragma endregion

	private:
		#pragma region Hierarchy

		// Whether something this is under is on its way out.
		bool UnderRemoved() const;

		#pragma endregion

		#pragma region Processing

		// The objects under one that hold components of one kind, or are
		// above one that does, in the order a walk meets them, each with where
		// those under it end. Found again only once the hierarchy has changed,
		// so a frame's walk passes over every object with nothing to run, and
		// still steps over all that a disabled one holds.
		struct Walk
		{
			typedef std::vector<ComponentBase*> GameObject::* Kind;

			struct Met
			{
				GameObject* object;
				size_t end;
			};

			const std::vector<Met>& Under(GameObject& root, Kind kind);

		private:
			// Adds object and what it holds, and answers whether any of it
			// had components of the kind.
			static bool Find(GameObject& object, Kind kind, std::vector<Met>& met);

			std::vector<Met> m_met{ };
			const GameObject* m_root = nullptr;
			Kind m_kind = nullptr;
			unsigned long long m_changes = 0;
		};

		// Adds the OnUpdate of this object and those under it to byLane, at
		// the lane each one's thread ID falls to among lanes, 0 for the caller.
		void Gather(std::vector<std::vector<ComponentBase*>>& byLane, size_t lanes, Walk& walk);

		// Adds the OnFixedUpdate of this object and those under it to updates.
		void GatherFixedUpdates(std::vector<ComponentBase*>& updates, Walk& walk);

		// Calls OnRender on its own components, drawn under world.
		void RenderOwn(const glm::mat4& world);

		// Calls OnPhysics on its components and those of the objects under it.
		void Physics(Walk& walk);

		#pragma endregion

		#pragma region Gui

		void Gui();

		#pragma endregion

		GameObject* parent;
		mutable size_t m_siblingAt = 0;
		std::atomic<bool> m_removed = false;

		char newName[128];
	};
};

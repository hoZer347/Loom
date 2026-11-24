#include "GameObject.h"

#include "ComponentRegistry.h"
#include "Engine.h"
#include "Scene.h"

#include "imgui.h"

#define GLM_ENABLE_EXPERIMENTAL
#include "glm/gtx/euler_angles.hpp"

#include <algorithm>
#include <thread>
#include <string>


namespace Loom
{
	namespace
	{
		// The GameObject whose OnRender the render walk is calling, and its
		// world matrix. Only the thread that draws reads or sets them.
		const GameObject* s_drawn = nullptr;
		const glm::mat4* s_drawnWorld = nullptr;
	};

	#pragma region Lifetime

	GameObject::GameObject(
		GameObject* parent,
		const std::string& name,
		const int& thread_id) :
		parent(parent)
	{
		SetName(name);

		newName[0] = '\0';

		m_threadID = thread_id;

		size_t i = num_objects.fetch_add(1);
	};

	GameObject::~GameObject()
	{
		// However it went, no walk kept from before it did still holds it.
		hierarchy_changes++;

		Task task =
			[children = std::move(m_children), components = std::move(m_components)]()
			{
				for (GameObject* const child : children)
					delete child;

				for (ComponentBase* const component : components)
					delete component;

				num_objects.fetch_add(-1);
			};

		if (Engine::isRunning) Engine::QueueTask(task);
		else task();
	};

	#pragma endregion

	#pragma region Components

	void GameObject::DetachComponent(ComponentBase* component)
	{
		if (component == nullptr)
			return;

		Engine::QueueTask(
			[this, component]()
			{
				if (std::find(
					m_components.begin(),
					m_components.end(),
					component) == m_components.end())
					return;

				for (std::vector<ComponentBase*>* list :
					{ &m_components, &m_updateables, &m_renderables, &m_physicsables, &m_fixedUpdateables })
					list->erase(
						std::remove(
							list->begin(),
							list->end(),
							component),
						list->end());

				std::erase_if(m_casters, [component](const Caster& caster) { return caster.component == component; });
				std::erase_if(m_meshes, [component](const Mesh* mesh) { return (const void*)mesh == (const void*)component; });

				component->OnDetach();

				delete component;
				hierarchy_changes++;
				m_componentChanges++;
				Touch();
			});
	};

	void GameObject::OrderComponents(const std::vector<ComponentBase*>& order)
	{
		auto placed = m_components.begin();

		for (ComponentBase* component : order)
		{
			const auto found = std::find(placed, m_components.end(), component);

			if (found == m_components.end())
				continue;

			std::rotate(placed, found, found + 1);
			placed++;
		};

		hierarchy_changes++;
		Touch();
	};

	#pragma endregion

	#pragma region Hierarchy

	bool GameObject::UnderRemoved() const
	{
		for (const GameObject* above = parent; above != nullptr; above = above->parent)
			if (above->m_removed)
				return true;

		return false;
	};

	void GameObject::RemoveChild(GameObject* child)
	{
		if (child == nullptr || child->parent != this || child->UnderRemoved())
			return;

		if (child->m_removed.exchange(true))
			return;

		// Found again by ID, since it may have moved under one deleted ahead of it.
		Engine::QueueTask(
			[child, id = child->m_ID]()
			{
				if (LoomObject::GetByID(id) == nullptr || child->UnderRemoved())
					return;

				std::vector<GameObject*>& siblings = child->parent->m_children;
				const size_t at = child->GetSiblingIndex();

				if (at < siblings.size())
				{
					if (at > 0)
						siblings[at - 1]->Touch(true);

					siblings.erase(siblings.begin() + at);
				};

				delete child;
				hierarchy_changes++;
			});
	};

	void GameObject::Destroy()
	{
		if (parent == nullptr)
		{
			std::cerr << "GameObject: the root cannot be destroyed" << std::endl;
			return;
		};

		Engine::QueueTask(
			[this]()
			{
				parent->RemoveChild(this);
			});
	};

	GameObject* GameObject::AddChild(const std::string& name)
	{
		GameObject* gameObject = new GameObject(this, name, m_threadID);

		Engine::QueueTask(
			[gameObject, this]()
			{
				if (!m_children.empty())
					m_children.back()->Touch(true);

				gameObject->m_siblingAt = m_children.size();
				m_children.emplace_back(gameObject);
				hierarchy_changes++;
				gameObject->Touch(true);
			});

		return gameObject;
	};

	void GameObject::SetParent(GameObject* new_parent, const GameObject* before)
	{
		Engine::QueueTask(
			[this, new_parent, before]()
			{
				if (parent == nullptr || new_parent == nullptr || before == this)
					return;

				for (const GameObject* above = new_parent; above != nullptr; above = above->parent)
					if (above == this)
						return;

				// Each place's sibling before it gets another after it.
				const size_t from = GetSiblingIndex();

				if (from < parent->m_children.size())
				{
					if (from > 0)
						parent->m_children[from - 1]->Touch(true);

					parent->m_children.erase(parent->m_children.begin() + from);
				};

				parent = new_parent;

				const size_t to = before && before->parent == parent ? before->GetSiblingIndex() : parent->m_children.size();

				if (to > 0)
					parent->m_children[to - 1]->Touch(true);

				m_siblingAt = to;
				parent->m_children.insert(parent->m_children.begin() + to, this);

				hierarchy_changes++;
				Touch(true);
			});
	};

	size_t GameObject::GetSiblingIndex() const
	{
		if (parent == nullptr)
			return 0;

		const std::vector<GameObject*>& siblings = parent->m_children;
		const size_t count = siblings.size();
		const size_t from = std::min(m_siblingAt, count == 0 ? 0 : count - 1);

		for (size_t distance = 0; distance < count; distance++)
		{
			if (from + distance < count && siblings[from + distance] == this)
				return m_siblingAt = from + distance;

			if (distance <= from && siblings[from - distance] == this)
				return m_siblingAt = from - distance;
		};

		return count;
	};

	#pragma endregion

	#pragma region Processing

	void GameObject::SetThreadID(int thread_id)
	{
		this->m_threadID = thread_id;
		for (auto& child : m_children)
			if (child->m_inherit_thread_id)
				child->SetThreadID(thread_id);
	};

	void GameObject::SetInheritThreadID(bool inherit)
	{
		m_inherit_thread_id = inherit;

		if (inherit && parent)
			SetThreadID(parent->m_threadID);
	};

	bool GameObject::Walk::Find(GameObject& object, Kind kind, std::vector<Met>& met)
	{
		const size_t at = met.size();
		bool any = !(object.*kind).empty();

		met.push_back({ &object, 0 });

		for (GameObject* child : object.m_children)
			any |= Find(*child, kind, met);

		if (any)
			met[at].end = met.size();
		else
			met.resize(at);

		return any;
	};

	const std::vector<GameObject::Walk::Met>& GameObject::Walk::Under(GameObject& root, Kind kind)
	{
		const unsigned long long changes = HierarchyChanges();

		if (m_root != &root || m_kind != kind || m_changes != changes)
		{
			m_met.clear();
			Find(root, kind, m_met);

			m_root = &root;
			m_kind = kind;
			m_changes = changes;
		};

		return m_met;
	};

	void GameObject::Gather(std::vector<std::vector<ComponentBase*>>& byLane, size_t lanes, Walk& walk)
	{
		const std::vector<Walk::Met>& met = walk.Under(*this, &GameObject::m_updateables);

		for (size_t at = 0; at < met.size();)
		{
			GameObject& object = *met[at].object;

			if (object.m_disabled)
			{
				at = met[at].end;
				continue;
			};

			at++;

			if (object.m_threadID <= Unprocessed || object.m_updateables.empty())
				continue;

			const size_t lane = object.m_threadID == 0 ? 0 : ((size_t)object.m_threadID - 1) % lanes + 1;

			if (lane >= byLane.size())
				byLane.resize(lane + 1);

			std::vector<ComponentBase*>& updates = byLane[lane];
			updates.insert(updates.end(), object.m_updateables.begin(), object.m_updateables.end());
		};
	};

	void GameObject::GatherFixedUpdates(std::vector<ComponentBase*>& updates, Walk& walk)
	{
		const std::vector<Walk::Met>& met = walk.Under(*this, &GameObject::m_fixedUpdateables);

		for (size_t at = 0; at < met.size();)
		{
			GameObject& object = *met[at].object;

			if (object.m_disabled)
			{
				at = met[at].end;
				continue;
			};

			at++;

			if (object.m_threadID > Unprocessed)
				updates.insert(updates.end(), object.m_fixedUpdateables.begin(), object.m_fixedUpdateables.end());
		};
	};

	void GameObject::RenderOwn(const glm::mat4& world)
	{
		if (!Draws())
			return;

		s_drawn = this;
		s_drawnWorld = &world;

		for (auto& renderable : m_renderables)
			renderable->OnRender();

		s_drawn = nullptr;
		s_drawnWorld = nullptr;
	};

	void GameObject::Physics(Walk& walk)
	{
		const std::vector<Walk::Met>& met = walk.Under(*this, &GameObject::m_physicsables);

		for (size_t at = 0; at < met.size();)
		{
			GameObject& object = *met[at].object;

			if (object.m_disabled)
			{
				at = met[at].end;
				continue;
			};

			at++;

			for (ComponentBase* physicsable : object.m_physicsables)
				physicsable->OnPhysics();
		};
	};

	#pragma endregion

	#pragma region Transform

	glm::vec3 Transform::EulerDegrees(const glm::quat& rotation)
	{
		// Matrix turns about Z, then X, then Y, which is glm's YXZ.
		float y = 0.0f, x = 0.0f, z = 0.0f;
		glm::extractEulerAngleYXZ(glm::mat4_cast(glm::normalize(rotation)), y, x, z);

		return glm::degrees(glm::vec3(x, y, z));
	};

	glm::quat Transform::Rotation(const glm::vec3& degrees)
	{
		const glm::vec3 radians = glm::radians(degrees);

		return glm::quat_cast(glm::eulerAngleYXZ(radians.y, radians.x, radians.z));
	};

	glm::mat4 GameObject::LocalMatrix() const
	{
		return transform.Matrix();
	};

	glm::mat4 GameObject::WorldMatrix() const
	{
		return parent ? WorldMatrix(parent->WorldMatrix()) : LocalMatrix();
	};

	glm::mat4 GameObject::WorldMatrix(const glm::mat4& above) const
	{
		// Under a parent that changes nothing, such as the scene's root.
		return above == glm::mat4(1.0f) ? LocalMatrix() : above * LocalMatrix();
	};

	glm::mat4 GameObject::DrawnMatrix() const
	{
		return s_drawn == this ? *s_drawnWorld : WorldMatrix();
	};

	#pragma endregion

	#pragma region Gui

	void GameObject::Gui()
	{
		ImGui::PushID(this);

		if (ImGui::TreeNode((void*)this, "%s", m_name.c_str()))
		{
			ImGui::SameLine();
			if (ImGui::Button("Add Child"))
				AddChild();

			if (parent)
			{
				ImGui::SameLine();
				if (ImGui::Button("Delete"))
					Destroy();
			};

			ImGui::SameLine();

			if (!m_inherit_thread_id)
			{
				ImGui::PushItemWidth(200);
				ImGui::Text("Thread ID (-1 is not processed): ");
				ImGui::SameLine();
				if (ImGui::SliderInt(" ", &*m_threadID, -1, std::thread::hardware_concurrency()))
					SetThreadID(m_threadID);
				ImGui::PopItemWidth();
				ImGui::SameLine();
			}
			else ImGui::Text("Thread ID: %i", *m_threadID);

			ImGui::SameLine();

			if (ImGui::Checkbox("Inherit Host Thread", &*m_inherit_thread_id))
				SetInheritThreadID(m_inherit_thread_id);

			ImGui::Text("Name: ");
			ImGui::SameLine();

			if (ImGui::InputText(std::to_string(m_ID).c_str(), newName, 128))
				m_name = newName;

			// Adding components
			if (ImGui::TreeNode("Add Component: "))
			{
				for (auto& [name, factory] : ComponentRegistry::All())
					if (ImGui::Button(name.c_str()))
						factory(*this);

				ImGui::TreePop();
			};

			// By instance, since a GameObject may carry two of a kind.
			if (ImGui::TreeNode("Remove Component: "))
			{
				for (ComponentBase* component : m_components)
				{
					ImGui::PushID(component);

					if (ImGui::Button(ComponentRegistry::NameOf(*component).c_str()))
						DetachComponent(component);

					ImGui::PopID();
				};

				ImGui::TreePop();
			};

			// A copy, since a component's GUI can attach another.
			const std::vector<ComponentBase*> components = m_components;

			for (ComponentBase* component : components)
				component->Gui();
			for (GameObject* child : m_children)
				child->Gui();

			ImGui::TreePop();
		};

		ImGui::PopID();
	};

	#pragma endregion
};

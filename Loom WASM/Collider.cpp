#include "Collider.h"

#include "Jobs.h"
#include "Simulation.h"

#include "glm/gtc/constants.hpp"

#include <algorithm>
#include <cmath>


namespace Loom
{
	namespace
	{
		constexpr int BOX_CORNERS = 8;
		constexpr int CIRCLE_SEGMENTS = 32;

		glm::mat4 WorldOf(const GameObject* gameObject)
		{
			return gameObject ? gameObject->WorldMatrix() : glm::mat4(1.0f);
		};
	};

	#pragma region Collider

	Collider::~Collider()
	{
		if (m_tree)
		{
			const std::unique_lock removing(ColliderTree::guard);
			m_tree->Remove(*this);
		};
	};

	void Collider::OnPhysics()
	{
		if (ColliderTree::current)
			ColliderTree::current->Enlist(*this);

		if (Simulation::current)
			Simulation::current->Note(*this);
	};

	void Collider::CatchUp() const
	{
		if (Refresh() && m_tree)
			m_tree->Resize(*this);
	};

	bool Collider::Raycast(const Ray& ray, RaycastHit& hit, float maxDistance)
	{
		const std::unique_lock catching(ColliderTree::guard);
		CatchUp();

		// One the tree holds that has not moved since is where the tree has
		// it, with no world to work out again for every ray.
		if (m_tree && m_tree->Unmoved(*this))
			return RaycastAt(nullptr, ray, hit, maxDistance);

		const glm::mat4 world = WorldOf(m_gameObject);

		return RaycastAt(&world, ray, hit, maxDistance);
	};

	void Collider::Raycasts(std::span<const Ray> rays, std::span<RaycastHit> hits, float maxDistance)
	{
		constexpr size_t RAY_GRAIN = 64;

		// Held throughout, and caught up once, so the pieces only read.
		const std::unique_lock catching(ColliderTree::guard);
		CatchUp();

		const bool synced = m_tree && m_tree->Unmoved(*this);
		const glm::mat4 world = synced ? glm::mat4(1.0f) : WorldOf(m_gameObject);

		Jobs::For(std::min(rays.size(), hits.size()), RAY_GRAIN,
			[this, &rays, &hits, &world, synced, maxDistance](size_t, size_t begin, size_t end)
			{
				for (size_t i = begin; i < end; i++)
					RaycastAt(synced ? nullptr : &world, rays[i], hits[i], hits[i].collider ? hits[i].distance : maxDistance);
			});
	};

	Bounds Collider::WorldBounds() const
	{
		const std::unique_lock catching(ColliderTree::guard);
		CatchUp();

		return BoundsIn(WorldOf(m_gameObject));
	};

	std::vector<glm::vec3> Collider::Wireframe() const
	{
		std::vector<glm::vec3> lines{ };

		const std::unique_lock catching(ColliderTree::guard);
		CatchUp();
		WireframeIn(WorldOf(m_gameObject), lines);

		return lines;
	};

	bool Collider::RaycastAt(const glm::mat4* world, const Ray& ray, RaycastHit& hit, float maxDistance)
	{
		if (glm::length(ray.direction) == 0.0f)
			return false;

		const Ray along{ ray.origin, glm::normalize(ray.direction) };
		RaycastHit found;

		if (!(world ? Intersect(*world, along, maxDistance, found) : IntersectSynced(along, maxDistance, found)))
			return false;

		found.collider = this;
		found.gameObject = m_gameObject;
		hit = found;

		return true;
	};

	#pragma endregion

	#pragma region Box Collider

	bool BoxCollider::Refresh() const
	{
		if (*center == m_center && *size == m_size)
			return false;

		m_center = *center;
		m_size = *size;

		return true;
	};

	Bounds BoxCollider::BoundsIn(const glm::mat4& world) const
	{
		const glm::vec3 half = glm::abs(*size) * 0.5f;

		const glm::vec3 middle = glm::vec3(world * glm::vec4(*center, 1.0f));

		// Each local axis's half-length, laid along the world axes it now spans.
		glm::vec3 reach(0.0f);

		for (int axis = 0; axis < glm::vec3::length(); axis++)
			reach += glm::abs(glm::vec3(world[axis])) * half[axis];

		return { middle - reach, middle + reach };
	};

	void BoxCollider::WireframeIn(const glm::mat4& world, std::vector<glm::vec3>& lines) const
	{
		const glm::vec3 half = glm::abs(*size) * 0.5f;

		// Corner i's bits pick its side of each axis, so an edge joins corners one bit apart.
		const auto corner =
			[this, &half, &world](int i)
			{
				glm::vec3 local = *center;

				for (int axis = 0; axis < glm::vec3::length(); axis++)
					local[axis] += (i >> axis & 1) ? half[axis] : -half[axis];

				return glm::vec3(world * glm::vec4(local, 1.0f));
			};

		for (int i = 0; i < BOX_CORNERS; i++)
			for (int axis = 0; axis < glm::vec3::length(); axis++)
				if ((i >> axis & 1) == 0)
				{
					lines.push_back(corner(i));
					lines.push_back(corner(i | 1 << axis));
				};
	};

	bool BoxCollider::Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const
	{
		if (!Contacts::Raycast(Contacts::Pose(*this, world), ray.origin, ray.direction, maxDistance, hit.distance, hit.normal))
			return false;

		hit.point = ray.GetPoint(hit.distance);

		return true;
	};

	#pragma endregion

	#pragma region Sphere Collider

	bool SphereCollider::Refresh() const
	{
		if (*center == m_center && *radius == m_radius)
			return false;

		m_center = *center;
		m_radius = *radius;

		return true;
	};

	void SphereCollider::InWorld(const glm::mat4& world, glm::vec3& worldCenter, float& worldRadius) const
	{
		const float scale = std::max({
			glm::length(glm::vec3(world[0])),
			glm::length(glm::vec3(world[1])),
			glm::length(glm::vec3(world[2])) });

		worldCenter = glm::vec3(world * glm::vec4(*center, 1.0f));
		worldRadius = std::abs(*radius) * scale;
	};

	Bounds SphereCollider::BoundsIn(const glm::mat4& world) const
	{
		glm::vec3 middle;
		float reach;

		InWorld(world, middle, reach);

		return { middle - glm::vec3(reach), middle + glm::vec3(reach) };
	};

	void SphereCollider::WireframeIn(const glm::mat4& world, std::vector<glm::vec3>& lines) const
	{
		glm::vec3 middle;
		float reach;

		InWorld(world, middle, reach);

		for (int axis = 0; axis < glm::vec3::length(); axis++)
		{
			const int across = (axis + 1) % glm::vec3::length();
			const int up = (axis + 2) % glm::vec3::length();

			const auto around =
				[&middle, &reach, &across, &up](int segment)
				{
					const float turn = glm::two_pi<float>() * segment / CIRCLE_SEGMENTS;

					glm::vec3 point = middle;
					point[across] += std::cos(turn) * reach;
					point[up] += std::sin(turn) * reach;

					return point;
				};

			for (int segment = 0; segment < CIRCLE_SEGMENTS; segment++)
			{
				lines.push_back(around(segment));
				lines.push_back(around(segment + 1));
			};
		};
	};

	bool SphereCollider::Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const
	{
		if (!Contacts::Raycast(Contacts::Pose(*this, world), ray.origin, ray.direction, maxDistance, hit.distance, hit.normal))
			return false;

		hit.point = ray.GetPoint(hit.distance);

		return true;
	};

	#pragma endregion
};

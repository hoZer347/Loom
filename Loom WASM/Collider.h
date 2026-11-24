#pragma once

#include "Loom API.h"

#include "Component.h"
#include "ColliderTree.h"
#include "Contacts.h"
#include "Physics.h"

#include "glm/glm.hpp"

#include <atomic>
#include <span>
#include <vector>


namespace Loom
{
	#pragma region Collider

	/**
	* Loom::Collider
	* - A shape on a GameObject that rays can hit, in the GameObject's own
	*   space, so it moves, turns and scales with its transform
	* - Each scene keeps its enabled colliders in a ColliderTree, which every
	*   physics step brings up to date (see Loom::Physics)
	* - GetComponent<Collider> finds whichever kind a GameObject has
	*/
	enum class ColliderShape { Box, Sphere, Mesh };

	struct LOOM_API Collider : ComponentBase
	{
		~Collider();

		// Has the scene's tree brought in step with where the collider is now.
		void OnPhysics() override;

		// The nearest point along the ray, within maxDistance, where it meets
		// this collider, where its transform has it now rather than where the
		// last physics step left it.
		bool Raycast(const Ray& ray, RaycastHit& hit, float maxDistance = INFINITE_DISTANCE);

		// Raycast for many rays, tried side by side across the cores, each
		// into the hit at its place. A hit that already names a collider is
		// kept unless this one is met nearer along its ray, so the nearest of
		// several colliders is found by asking each in turn, and one that
		// names none is left so where its ray misses.
		void Raycasts(std::span<const Ray> rays, std::span<RaycastHit> hits, float maxDistance = INFINITE_DISTANCE);

		// What the collider covers now, as a box in world space.
		Bounds WorldBounds() const;

		// Its outline where it is now, in world space, as a list of lines two
		// points each, for an editor to draw. None for a shape that is its
		// mesh's, which the selection's own outline already shows, and whose
		// every edge would cost too much to draw each frame.
		std::vector<glm::vec3> Wireframe() const;

		// A trigger reports what overlaps it, through OnTriggerEnter and the
		// rest, and pushes nothing away.
		virtual bool IsTrigger() const = 0;

		virtual ColliderShape Shape() const = 0;

	protected:
		// Catches up with what the shape is made from, its own fields or
		// another component, before it is synced or asked for anything
		// directly. Whether the shape changed since it last looked.
		virtual bool Refresh() const { return false; };

		virtual Bounds BoundsIn(const glm::mat4& world) const = 0;
		virtual void WireframeIn(const glm::mat4& world, std::vector<glm::vec3>& lines) const { };

		// With the ray's direction normalised; fills in point, normal and
		// distance on a hit.
		virtual bool Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const = 0;

		// Intersect where the last sync found it, for a shape that keeps
		// something made there to answer from.
		virtual bool IntersectSynced(const Ray& ray, float maxDistance, RaycastHit& hit) const { return Intersect(m_synced, ray, maxDistance, hit); };

	private:
		friend struct ColliderTree;
		friend struct Simulation;

		// Raycast under world, or where the last sync found it for none.
		bool RaycastAt(const glm::mat4* world, const Ray& ray, RaycastHit& hit, float maxDistance);

		// Refresh, between syncs: a shape that changed is refitted in its tree,
		// so the tree's raycasts still reach all of it.
		void CatchUp() const;

		ColliderTree* m_tree = nullptr;
		int m_node = ColliderTree::NONE;

		// Where the last sync found it, which the tree's raycasts test against,
		// with the box it covered there and its shape posed there. The tree's
		// Measure and Resize keep all three current.
		glm::mat4 m_synced{ 1.0f };
		mutable Bounds m_bounds{ };

		// Its GameObject's transform, and each one's above it, at that sync:
		// while all are as they were, so is its world. Kept for this many
		// levels; a collider further down is worked out again at every sync.
		static constexpr int SYNCED_LEVELS = 4;

		struct Placed
		{
			const GameObject* object;
			glm::vec3 position;
			glm::vec3 rotation;
			glm::vec3 scale;
		};

		Placed m_placed[SYNCED_LEVELS]{ };
		int m_placedLevels = 0;

		mutable Contacts::Shape m_shape{ };

		// The body it moves with during a physics step, as the simulation
		// numbers them, or -1 for none.
		int m_body = -1;

		// Whether its GameObject has a component told of contacts, as of the
		// step's walk, which a step solving on its own thread reads in place
		// of the components a GUI may be attaching to.
		bool m_listens = false;

		// The order colliders were made in, which orders each pair's two the
		// same way every run, as their addresses do not. Atomic, as colliders
		// may be made on any thread.
		static inline std::atomic<unsigned> s_made{ 0 };
		const unsigned m_made = s_made++;
	};

	#pragma endregion

	#pragma region Box Collider

	/**
	* Loom::BoxCollider
	* - A box of size around center, hit from outside: a ray starting inside
	*   does not hit it
	* - Under a parent scaled unevenly and turned, which would shear it, it is
	*   taken as the box its own axes make, as Unity's is
	*/
	struct LOOM_API BoxCollider : Component<BoxCollider, "Physics", Collider>
	{
		bool IsTrigger() const override { return isTrigger; };
		ColliderShape Shape() const override { return ColliderShape::Box; };

		Serial<glm::vec3> center;
		Serial<glm::vec3> size = glm::vec3(1.0f);
		Serial<bool> isTrigger;

	protected:
		bool Refresh() const override;

		Bounds BoundsIn(const glm::mat4& world) const override;
		void WireframeIn(const glm::mat4& world, std::vector<glm::vec3>& lines) const override;
		bool Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const override;

	private:
		// What center and size were when last refreshed.
		mutable glm::vec3 m_center{ 0.0f };
		mutable glm::vec3 m_size{ 0.0f };
	};

	#pragma endregion

	#pragma region Sphere Collider

	/**
	* Loom::SphereCollider
	* - A sphere of radius around center. A transform scaled unevenly keeps it
	*   round, sized by its largest scale, as Unity's is
	* - Hit from outside: a ray starting inside does not hit it
	*/
	struct LOOM_API SphereCollider : Component<SphereCollider, "Physics", Collider>
	{
		bool IsTrigger() const override { return isTrigger; };
		ColliderShape Shape() const override { return ColliderShape::Sphere; };

		// Where it is and how big, in world space, posed by world.
		void InWorld(const glm::mat4& world, glm::vec3& worldCenter, float& worldRadius) const;

		Serial<glm::vec3> center;
		Serial<float> radius = 0.5f;
		Serial<bool> isTrigger;

	protected:
		bool Refresh() const override;

		Bounds BoundsIn(const glm::mat4& world) const override;

		// A circle around each world axis, as Unity draws it.
		void WireframeIn(const glm::mat4& world, std::vector<glm::vec3>& lines) const override;
		bool Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const override;

	private:
		// What center and radius were when last refreshed.
		mutable glm::vec3 m_center{ 0.0f };
		mutable float m_radius = 0.0f;
	};

	#pragma endregion
};

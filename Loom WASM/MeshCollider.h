#pragma once

#include "Loom API.h"

#include "Collider.h"

#include "glm/glm.hpp"

#include <cstdint>
#include <vector>


namespace Loom
{
	struct Mesh;

	/**
	* Loom::MeshCollider
	* - The triangles of the Mesh on the same GameObject, drawn as triangles,
	*   strips or fans, through its indices when it has them; a mesh of points
	*   or lines has none to hit, and neither does a GameObject without a Mesh
	* - Hit from either side, as Loom draws a mesh from either side, with the
	*   normal turned back toward the ray. So unlike Unity's, a ray starting
	*   inside a closed mesh hits it on the way out
	* - Keeps its own tree of the triangles, rebuilt when the mesh's vertices,
	*   indices or primitive have changed since it last looked: at every
	*   physics step, and when asked for a raycast or its bounds directly
	* - Has no wireframe for the editor to draw
	*/
	struct LOOM_API MeshCollider : Component<MeshCollider, "Physics", Collider>
	{
		#pragma region Collider

		size_t TriangleCount() const { return m_triangles.size(); };

		bool IsTrigger() const override { return isTrigger; };
		ColliderShape Shape() const override { return ColliderShape::Mesh; };

		Serial<bool> isTrigger;

		#pragma endregion

		#pragma region Posing

		// Puts the triangles where world has them, for TrianglesNear: done
		// when the collider is synced somewhere new, so that finding contacts
		// against it moves nothing.
		void Pose(const glm::mat4& world) const;

		// The triangles that may reach into near, a box in world space, as
		// the last Pose put them: three corners each.
		void TrianglesNear(const Bounds& near, std::vector<glm::vec3>& corners) const;

		// Intersect, against the triangles where the last Pose put them.
		bool IntersectPosed(const Ray& ray, float maxDistance, RaycastHit& hit) const;

		#pragma endregion

	protected:
		#pragma region Collider

		bool Refresh() const override;

		Bounds BoundsIn(const glm::mat4& world) const override;
		bool Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const override;
		bool IntersectSynced(const Ray& ray, float maxDistance, RaycastHit& hit) const override { return IntersectPosed(ray, maxDistance, hit); };

		#pragma endregion

	private:
		#pragma region Tree

		struct Triangle
		{
			glm::vec3 corners[3];

			glm::vec3 Centre() const;
		};

		// Up to four children, so that a ray tries all their boxes at once and
		// the tree is half as deep as one of pairs. Each is a branch further
		// on, or a leaf: a run of triangles.
		struct Branch
		{
			// Where each child's branch is, or its leaf's first triangle.
			uint32_t children[BoundsQuad::BOXES]{ };

			// A leaf's triangles; 0 for a branch.
			uint8_t counts[BoundsQuad::BOXES]{ };

			uint32_t used = 0;
		};

		// The box around a run of triangles.
		static Bounds Box(const std::vector<Triangle>& triangles, uint32_t first, uint32_t count);

		void Rebuild() const;

		// The nearest of triangles the ray meets within nearest, through the
		// tree with boxes as each branch's children's: its distance, in place
		// of nearest, and its face's normal, of any length.
		bool Nearest(const std::vector<Triangle>& triangles, const std::vector<BoundsQuad>& boxes, const Ray& ray, float& nearest, glm::vec3& normal) const;

		// Puts the half of a run of triangles lying lower along the way their
		// centres spread the most first, and answers how many that is.
		uint32_t Halve(uint32_t first, uint32_t count) const;

		// Makes the branch over a run of triangles and all under it, and
		// answers where it is.
		uint32_t Build(uint32_t first, uint32_t count) const;

		#pragma endregion

		#pragma region Source

		// What the tree was built from, to tell when the mesh has changed: the
		// mesh, the version of its vertices, and the vertices themselves, for
		// when a new version holds the same ones.
		mutable const Mesh* m_sourceMesh = nullptr;
		mutable unsigned long long m_sourceVersion = 0;
		mutable std::vector<float> m_source{ };
		mutable std::vector<uint32_t> m_indices{ };
		mutable uint32_t m_primitive = 0;

		#pragma endregion

		#pragma region Tree

		// The triangles, the tree's branches from the root on, each branch's
		// children's boxes, and the box around them all.
		mutable std::vector<Triangle> m_triangles{ };
		mutable std::vector<Branch> m_branches{ };
		mutable std::vector<BoundsQuad> m_boxes{ };
		mutable Bounds m_bounds{ };

		// The triangles, and each branch's children's boxes, as the last Pose
		// put them.
		mutable std::vector<Triangle> m_posed{ };
		mutable std::vector<BoundsQuad> m_posedBoxes{ };

		#pragma endregion
	};
};

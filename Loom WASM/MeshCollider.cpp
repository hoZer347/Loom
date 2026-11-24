#include "MeshCollider.h"

#include "Mesh.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>


namespace Loom
{
	namespace
	{
		constexpr size_t COMPONENTS = 3;
		constexpr uint32_t CORNERS = 3;

		// At most this many triangles are tested one by one rather than split.
		constexpr uint32_t LEAF_TRIANGLES = 4;

		// A branch leaves at most three more waiting than it took, and halving
		// twice a branch keeps depth near log4 of the triangles, so those
		// waiting stay far below this.
		constexpr size_t MOST_PENDING = 64;

		constexpr uint32_t BOX_CORNERS = 8;

		Bounds Around(const glm::vec3& point)
		{
			return { point, point };
		};
	};

	#pragma region Collider

	bool MeshCollider::Refresh() const
	{
		static const std::vector<float> no_vertices{ };
		static const std::vector<uint32_t> no_indices{ };

		// Read through const, so looking does not count as changing them.
		const Mesh* mesh = m_gameObject ? m_gameObject->GetComponent<Mesh>() : nullptr;

		const std::vector<float>& vertices = mesh ? *mesh->m_vertices : no_vertices;
		const std::vector<uint32_t>& indices = mesh ? mesh->m_indices : no_indices;
		const uint32_t primitive = mesh ? (uint32_t)*mesh->primitive_id : (uint32_t)Mesh::Triangles;
		const unsigned long long version = mesh ? mesh->VersionOf(&mesh->m_vertices) : 0;

		if (primitive == m_primitive && indices == m_indices)
		{
			if (mesh == m_sourceMesh && version == m_sourceVersion)
				return false;

			m_sourceMesh = mesh;
			m_sourceVersion = version;

			if (vertices == m_source)
				return false;
		};

		m_sourceMesh = mesh;
		m_sourceVersion = version;
		m_source = vertices;
		m_indices = indices;
		m_primitive = primitive;

		Rebuild();

		return true;
	};

	Bounds MeshCollider::BoundsIn(const glm::mat4& world) const
	{
		if (m_branches.empty())
			return Around(glm::vec3(world[3]));

		const glm::vec3 middle = glm::vec3(world * glm::vec4(m_bounds.Center(), 1.0f));
		const glm::vec3 half = m_bounds.Extents();

		glm::vec3 reach(0.0f);

		for (int axis = 0; axis < glm::vec3::length(); axis++)
			reach += glm::abs(glm::vec3(world[axis])) * half[axis];

		return { middle - reach, middle + reach };
	};

	bool MeshCollider::Intersect(const glm::mat4& world, const Ray& ray, float maxDistance, RaycastHit& hit) const
	{
		if (m_branches.empty() || glm::determinant(glm::mat3(world)) == 0.0f)
			return false;

		const glm::mat4 toLocal = glm::inverse(world);

		// As in BoxCollider: the same parameter is the world distance.
		const Ray local
		{
			glm::vec3(toLocal * glm::vec4(ray.origin, 1.0f)),
			glm::mat3(toLocal) * ray.direction
		};

		float nearest = maxDistance;
		glm::vec3 normal(0.0f);
		const bool found = Nearest(m_triangles, m_boxes, local, nearest, normal);

		if (!found)
			return false;

		glm::vec3 outward = glm::normalize(glm::transpose(glm::mat3(toLocal)) * normal);

		if (glm::dot(outward, ray.direction) > 0.0f)
			outward = -outward;

		hit.point = ray.GetPoint(nearest);
		hit.normal = outward;
		hit.distance = nearest;

		return true;
	};

	#pragma endregion

	#pragma region Posing

	void MeshCollider::Pose(const glm::mat4& world) const
	{
		m_posed.resize(m_triangles.size());

		for (size_t i = 0; i < m_triangles.size(); i++)
			for (uint32_t corner = 0; corner < CORNERS; corner++)
				m_posed[i].corners[corner] = glm::vec3(world * glm::vec4(m_triangles[i].corners[corner], 1.0f));

		// Children follow their branch, so from the back each branch's are boxed first.
		m_posedBoxes.resize(m_branches.size());

		for (size_t i = m_branches.size(); i-- > 0; )
		{
			const Branch& branch = m_branches[i];

			for (uint32_t child = 0; child < branch.used; child++)
			{
				if (branch.counts[child] != 0)
				{
					m_posedBoxes[i].Set(child, Box(m_posed, branch.children[child], branch.counts[child]));
					continue;
				};

				const uint32_t below = branch.children[child];
				Bounds bounds = m_posedBoxes[below].At(0);

				for (uint32_t other = 1; other < m_branches[below].used; other++)
					bounds = bounds.Union(m_posedBoxes[below].At(other));

				m_posedBoxes[i].Set(child, bounds);
			};
		};
	};

	void MeshCollider::TrianglesNear(const Bounds& near, std::vector<glm::vec3>& corners) const
	{
		if (m_posedBoxes.empty())
			return;

		struct Child
		{
			uint32_t branch;
			uint32_t child;
		};

		std::array<Child, MOST_PENDING> pending;
		size_t count = 0;

		// Last child first, so they come back off in the triangles' order.
		const auto enter =
			[this, &near, &pending, &count](uint32_t index)
			{
				for (uint32_t child = m_branches[index].used; child-- > 0; )
					if (m_posedBoxes[index].At(child).Overlaps(near))
						pending[count++] = { index, child };
			};

		enter(0);

		while (count > 0)
		{
			const Child next = pending[--count];
			const Branch& branch = m_branches[next.branch];
			const uint32_t first = branch.children[next.child];

			if (branch.counts[next.child] == 0)
			{
				enter(first);
				continue;
			};

			// Only those whose own boxes reach near, since a shape test costs far more.
			for (uint32_t i = first; i < first + branch.counts[next.child]; i++)
			{
				const glm::vec3* posed = m_posed[i].corners;

				if (Around(posed[0]).Union(Around(posed[1])).Union(Around(posed[2])).Overlaps(near))
					corners.insert(corners.end(), posed, posed + CORNERS);
			};
		};
	};

	bool MeshCollider::IntersectPosed(const Ray& ray, float maxDistance, RaycastHit& hit) const
	{
		float nearest = maxDistance;
		glm::vec3 normal(0.0f);

		if (m_posedBoxes.empty() || !Nearest(m_posed, m_posedBoxes, ray, nearest, normal))
			return false;

		const float length = glm::length(normal);

		if (length == 0.0f)
			return false;

		hit.point = ray.GetPoint(nearest);
		hit.normal = glm::dot(normal, ray.direction) > 0.0f ? -normal / length : normal / length;
		hit.distance = nearest;

		return true;
	};

	#pragma endregion

	#pragma region Tree

	glm::vec3 MeshCollider::Triangle::Centre() const
	{
		return (corners[0] + corners[1] + corners[2]) / (float)CORNERS;
	};

	Bounds MeshCollider::Box(const std::vector<Triangle>& triangles, uint32_t first, uint32_t count)
	{
		Bounds bounds = Around(triangles[first].corners[0]);

		for (uint32_t i = first; i < first + count; i++)
			for (const glm::vec3& corner : triangles[i].corners)
				bounds = bounds.Union(Around(corner));

		return bounds;
	};

	void MeshCollider::Rebuild() const
	{
		m_triangles.clear();
		m_branches.clear();
		m_boxes.clear();

		const size_t vertices = m_source.size() / COMPONENTS;

		// The corners in drawing order: through the indices when there are any.
		const size_t points = m_indices.empty() ? vertices : m_indices.size();

		const auto vertex =
			[this](size_t corner)
			{
				return m_indices.empty() ? corner : (size_t)m_indices[corner];
			};

		const auto point =
			[this](size_t i)
			{
				return glm::vec3(m_source[i * COMPONENTS], m_source[i * COMPONENTS + 1], m_source[i * COMPONENTS + 2]);
			};

		// An index past the vertices leaves its triangle out.
		const auto add =
			[this, &vertex, &point, vertices](size_t a, size_t b, size_t c)
			{
				const size_t corners[] = { vertex(a), vertex(b), vertex(c) };

				for (const size_t corner : corners)
					if (corner >= vertices)
						return;

				m_triangles.push_back({ { point(corners[0]), point(corners[1]), point(corners[2]) } });
			};

		switch (m_primitive)
		{
		case Mesh::Triangles:
			for (size_t i = 0; i + CORNERS <= points; i += CORNERS)
				add(i, i + 1, i + 2);
			break;

		case Mesh::TriangleStrip:
			for (size_t i = 0; i + CORNERS <= points; i++)
				add(i, i + 1, i + 2);
			break;

		case Mesh::TriangleFan:
			for (size_t i = 1; i + 1 < points; i++)
				add(0, i, i + 1);
			break;

		default:
			break;
		};

		if (m_triangles.empty())
			return;

		m_bounds = Box(m_triangles, 0, (uint32_t)m_triangles.size());
		Build(0, (uint32_t)m_triangles.size());
	};

	uint32_t MeshCollider::Halve(uint32_t first, uint32_t count) const
	{
		Bounds centres = Around(m_triangles[first].Centre());

		for (uint32_t i = first; i < first + count; i++)
			centres = centres.Union(Around(m_triangles[i].Centre()));

		const glm::vec3 spread = centres.max - centres.min;
		const int axis = spread.x > spread.y
			? (spread.x > spread.z ? 0 : 2)
			: (spread.y > spread.z ? 1 : 2);

		const uint32_t half = count / 2;

		std::nth_element(
			m_triangles.begin() + first,
			m_triangles.begin() + first + half,
			m_triangles.begin() + first + count,
			[axis](const Triangle& a, const Triangle& b) { return a.Centre()[axis] < b.Centre()[axis]; });

		return half;
	};

	uint32_t MeshCollider::Build(uint32_t first, uint32_t count) const
	{
		struct Run
		{
			uint32_t first;
			uint32_t count;
		};

		std::array<Run, BoundsQuad::BOXES> runs;
		uint32_t used = 0;

		// Halved, and each half too big for a leaf halved again.
		if (count <= LEAF_TRIANGLES)
			runs[used++] = { first, count };
		else
		{
			const uint32_t half = Halve(first, count);

			for (const Run& side : { Run{ first, half }, Run{ first + half, count - half } })
			{
				if (side.count <= LEAF_TRIANGLES)
				{
					runs[used++] = side;
					continue;
				};

				const uint32_t quarter = Halve(side.first, side.count);

				runs[used++] = { side.first, quarter };
				runs[used++] = { side.first + quarter, side.count - quarter };
			};
		};

		const uint32_t index = (uint32_t)m_branches.size();
		m_branches.emplace_back();
		m_boxes.emplace_back();
		m_branches[index].used = used;

		// Building below moves the branches, so this one is found again each time.
		for (uint32_t child = 0; child < used; child++)
		{
			const Run& run = runs[child];
			const bool leaf = run.count <= LEAF_TRIANGLES;
			const uint32_t at = leaf ? run.first : Build(run.first, run.count);

			m_boxes[index].Set(child, Box(m_triangles, run.first, run.count));
			m_branches[index].children[child] = at;
			m_branches[index].counts[child] = leaf ? (uint8_t)run.count : 0;
		};

		return index;
	};

	bool MeshCollider::Nearest(const std::vector<Triangle>& triangles, const std::vector<BoundsQuad>& boxes, const Ray& ray, float& nearest, glm::vec3& normal) const
	{
		bool found = false;
		const RaySlabs slabs(ray);

		struct Child
		{
			uint32_t branch;
			uint32_t child;
			float entry;
		};

		std::array<Child, MOST_PENDING> pending;
		size_t count = 0;

		// Last child first, so they come back off in the triangles' order.
		// Only those entered are gone through, since which those are cannot
		// be guessed and a wrong guess costs more than the test.
		const auto enter =
			[this, &boxes, &slabs, &nearest, &pending, &count](uint32_t index)
			{
				float entries[BoundsQuad::BOXES];
				uint32_t entered = (uint32_t)slabs.Entries(boxes[index], nearest, entries) & ((1u << m_branches[index].used) - 1);

				while (entered != 0)
				{
					const uint32_t child = (uint32_t)std::bit_width(entered) - 1;

					pending[count++] = { index, child, entries[child] };
					entered ^= 1u << child;
				};
			};

		enter(0);

		while (count > 0)
		{
			const Child next = pending[--count];

			if (next.entry > nearest)
				continue;

			const Branch& branch = m_branches[next.branch];
			const uint32_t first = branch.children[next.child];

			if (branch.counts[next.child] == 0)
			{
				enter(first);
				continue;
			};

			// Moller and Trumbore's test, in their names, from either side.
			// All of it is worked out before any of it is tried, for the same
			// reason. A triangle edge on to the ray divides by nothing, and
			// what that leaves passes none of these.
			for (uint32_t i = first; i < first + branch.counts[next.child]; i++)
			{
				const glm::vec3* corners = triangles[i].corners;
				const glm::vec3 edge1 = corners[1] - corners[0];
				const glm::vec3 edge2 = corners[2] - corners[0];

				const glm::vec3 p = glm::cross(ray.direction, edge2);
				const float determinant = glm::dot(edge1, p);

				const glm::vec3 offset = ray.origin - corners[0];
				const glm::vec3 q = glm::cross(offset, edge1);

				const float u = glm::dot(offset, p) / determinant;
				const float v = glm::dot(ray.direction, q) / determinant;
				const float distance = glm::dot(edge2, q) / determinant;

				const bool inside = (u >= 0.0f) & (v >= 0.0f) & (u + v <= 1.0f);
				const bool reached = (distance >= 0.0f) & (distance <= nearest);

				if (!(inside & reached))
					continue;

				nearest = distance;
				normal = glm::cross(edge1, edge2);
				found = true;
			};
		};

		return found;
	};

	#pragma endregion
};

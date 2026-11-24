#pragma once

#include "Loom API.h"

#include "glm/glm.hpp"

#include <cmath>
#include <limits>
#include <vector>

#if defined(_M_X64) || defined(__SSE2__)
#include <immintrin.h>
#endif


namespace Loom
{
	struct Collider;
	struct GameObject;

	#pragma region Rays

	constexpr float INFINITE_DISTANCE = std::numeric_limits<float>::infinity();

	/**
	* Loom::Ray
	* - A half-line from origin along direction. Raycasts normalise direction
	*   themselves, so distances along a ray are always world units
	*/
	struct Ray final
	{
		glm::vec3 origin{ 0.0f };
		glm::vec3 direction{ 0.0f, 0.0f, -1.0f };

		glm::vec3 GetPoint(float distance) const { return origin + direction * distance; };
	};

	/**
	* Loom::RaycastHit
	* - Where a ray first met a collider: the point on its surface, the
	*   surface's outward normal there, and how far along the ray that was
	*/
	struct RaycastHit final
	{
		Collider* collider = nullptr;
		GameObject* gameObject = nullptr;

		glm::vec3 point{ 0.0f };
		glm::vec3 normal{ 0.0f };
		float distance = 0.0f;
	};

	#pragma endregion

	#pragma region Bounds

	/**
	* Loom::Bounds
	* - An axis-aligned box from min to max, in whatever space its user is in:
	*   world space in the collider tree, a collider's own space in BoxCollider
	*/
	struct LOOM_API Bounds final
	{
		glm::vec3 min{ 0.0f };
		glm::vec3 max{ 0.0f };

		glm::vec3 Center() const { return (min + max) * 0.5f; };
		glm::vec3 Extents() const { return (max - min) * 0.5f; };

		// These are asked millions of times a second by the collider tree, so
		// are inline, and compare all six sides at once rather than branch on
		// each.

		// Half the surface area, which is all the tree's cost estimates compare.
		float HalfArea() const
		{
			const glm::vec3 size = max - min;

			return size.x * size.y + size.y * size.z + size.z * size.x;
		};

		bool Contains(const Bounds& inner) const
		{
			return (min.x <= inner.min.x) & (min.y <= inner.min.y) & (min.z <= inner.min.z)
				& (inner.max.x <= max.x) & (inner.max.y <= max.y) & (inner.max.z <= max.z);
		};

		bool Overlaps(const Bounds& other) const
		{
			return (min.x <= other.max.x) & (min.y <= other.max.y) & (min.z <= other.max.z)
				& (other.min.x <= max.x) & (other.min.y <= max.y) & (other.min.z <= max.z);
		};

		// Parenthesised, past windows.h's min and max macros.
		Bounds Union(const Bounds& other) const { return { (glm::min)(min, other.min), (glm::max)(max, other.max) }; };
		Bounds Expanded(float margin) const { return { min - glm::vec3(margin), max + glm::vec3(margin) }; };

		// The stretch of the ray's parameter that lies inside the box, entry
		// negative when the origin is inside, and the axis the ray enters
		// through. False when the ray's line misses the box.
		bool IntersectRay(const Ray& ray, float& entry, float& exit, int& entryAxis) const;
	};

	#pragma endregion

	#pragma region Slabs

	/**
	* Loom::BoundsQuad
	* - Four boxes held an axis at a time, so that RaySlabs tries a ray
	*   against them all at once
	*/
	struct BoundsQuad final
	{
		static constexpr int BOXES = 4;
		static constexpr int AXES = 3;

		void Set(int box, const Bounds& bounds)
		{
			for (int axis = 0; axis < AXES; axis++)
			{
				min[axis][box] = bounds.min[axis];
				max[axis][box] = bounds.max[axis];
			};
		};

		Bounds At(int box) const
		{
			return { { min[0][box], min[1][box], min[2][box] }, { max[0][box], max[1][box], max[2][box] } };
		};

		float min[AXES][BOXES]{ };
		float max[AXES][BOXES]{ };
	};

	/**
	* Loom::RaySlabs
	* - A ray readied to be tried against many boxes, as a tree of them tries
	*   it. A box's slabs are crossed at (plane - origin) / direction, so the
	*   division is done once for them all, and the three axes are tried at
	*   once
	*/
	struct RaySlabs final
	{
		// What Entry answers for a box the ray misses.
		static constexpr float MISSED = std::numeric_limits<float>::infinity();

		explicit RaySlabs(const Ray& ray)
		{
			glm::vec3 inverse;

			for (int axis = 0; axis < glm::vec3::length(); axis++)
			{
				const float along = ray.direction[axis];
				inverse[axis] = along != 0.0f ? 1.0f / along : std::copysign(PARALLEL, along);
			};

#if defined(_M_X64) || defined(__SSE2__)
			m_from = _mm_setr_ps(ray.origin.x, ray.origin.y, ray.origin.z, 0.0f);
			m_across = _mm_setr_ps(inverse.x, inverse.y, inverse.z, 0.0f);

			for (int axis = 0; axis < BoundsQuad::AXES; axis++)
			{
				m_fromEach[axis] = _mm_set1_ps(ray.origin[axis]);
				m_acrossEach[axis] = _mm_set1_ps(inverse[axis]);
			};
#else
			m_from = ray.origin;
			m_across = inverse;
#endif
		};

		// How far along the ray it enters bounds, which is negative from
		// inside them, or MISSED.
		float Entry(const Bounds& bounds) const
		{
#if defined(_M_X64) || defined(__SSE2__)
			// The fourth lane is never read. max is loaded from min's last
			// float on, so nothing past the box is, then turned into place.
			const __m128 fromZ = _mm_loadu_ps(&bounds.min.z);
			const __m128 toMin = _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(&bounds.min.x), m_from), m_across);
			const __m128 toMax = _mm_mul_ps(_mm_sub_ps(_mm_shuffle_ps(fromZ, fromZ, MAX_LANES), m_from), m_across);

			const __m128 nearer = _mm_min_ps(toMin, toMax);
			const __m128 farther = _mm_max_ps(toMin, toMax);

			const float entry = _mm_cvtss_f32(_mm_max_ss(_mm_max_ss(nearer, _mm_shuffle_ps(nearer, nearer, Y_LANE)), _mm_shuffle_ps(nearer, nearer, Z_LANE)));
			const float exit = _mm_cvtss_f32(_mm_min_ss(_mm_min_ss(farther, _mm_shuffle_ps(farther, farther, Y_LANE)), _mm_shuffle_ps(farther, farther, Z_LANE)));
#else
			const glm::vec3 toMin = (bounds.min - m_from) * m_across;
			const glm::vec3 toMax = (bounds.max - m_from) * m_across;

			const glm::vec3 nearer = (glm::min)(toMin, toMax);
			const glm::vec3 farther = (glm::max)(toMin, toMax);

			const float entry = (std::max)((std::max)(nearer.x, nearer.y), nearer.z);
			const float exit = (std::min)((std::min)(farther.x, farther.y), farther.z);
#endif

			return entry <= exit && exit >= 0.0f ? entry : MISSED;
		};

		// Which of quad's boxes the ray enters no further along than within,
		// a bit each, and how far along it enters each of those into entries,
		// which holds one for every box.
		int Entries(const BoundsQuad& quad, float within, float* entries) const
		{
#if defined(_M_X64) || defined(__SSE2__)
			__m128 entry = _mm_set1_ps(-MISSED);
			__m128 exit = _mm_set1_ps(MISSED);

			for (int axis = 0; axis < BoundsQuad::AXES; axis++)
			{
				const __m128 toMin = _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(quad.min[axis]), m_fromEach[axis]), m_acrossEach[axis]);
				const __m128 toMax = _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(quad.max[axis]), m_fromEach[axis]), m_acrossEach[axis]);

				entry = _mm_max_ps(entry, _mm_min_ps(toMin, toMax));
				exit = _mm_min_ps(exit, _mm_max_ps(toMin, toMax));
			};

			_mm_storeu_ps(entries, entry);

			const __m128 crossed = _mm_and_ps(_mm_cmple_ps(entry, exit), _mm_cmpge_ps(exit, _mm_setzero_ps()));

			return _mm_movemask_ps(_mm_and_ps(crossed, _mm_cmple_ps(entry, _mm_set1_ps(within))));
#else
			int entered = 0;

			for (int box = 0; box < BoundsQuad::BOXES; box++)
			{
				entries[box] = Entry(quad.At(box));

				if (entries[box] != MISSED && entries[box] <= within)
					entered |= 1 << box;
			};

			return entered;
#endif
		};

	private:
		// The inverse direction along a parallel axis, so its slab is never crossed.
		static constexpr float PARALLEL = 1e30f;

#if defined(_M_X64) || defined(__SSE2__)
		// Shuffles bringing y and z to the first lane, and max's three
		// floats, loaded one lane late, back to the first three.
		static constexpr int Y_LANE = 1;
		static constexpr int Z_LANE = 2;
		static constexpr int MAX_LANES = _MM_SHUFFLE(0, 3, 2, 1);

		__m128 m_from;
		__m128 m_across;

		// Each axis of those in every lane, for four boxes at once.
		__m128 m_fromEach[BoundsQuad::AXES];
		__m128 m_acrossEach[BoundsQuad::AXES];
#else
		glm::vec3 m_from;
		glm::vec3 m_across;
#endif
	};

	// Entry reads a box as six floats in a row.
	static_assert(sizeof(Bounds) == sizeof(float) * 6);

	#pragma endregion

	/**
	* Loom::Physics
	* - Raycasts against every open scene, as Unity's Physics.Raycast does. A
	*   scene's own Scene::Raycast keeps to that scene
	* - The engine steps every scene's physics at a fixed rate, as Unity's
	*   FixedUpdate does: as many steps of FixedDeltaTime as the frame's time
	*   covers, up to a few sixtieths of a second's worth, each after its
	*   OnFixedUpdate and before OnUpdate. The last of them is solved on a
	*   thread of its own while the GUI is drawn. Scene::Physics takes one
	*   step by hand
	* - A collider is where the scene's last physics step left it, so one
	*   moved in OnUpdate is found where it went after the next step
	* - Any thread may raycast, or ask a collider where it is, while others do
	* - A ray that starts inside a box or sphere does not hit it
	*/
	namespace Physics
	{
		#pragma region Settings

		LOOM_API glm::vec3 GetGravity();
		LOOM_API void SetGravity(const glm::vec3& gravity);

		// Seconds a physics step covers. One that is not above zero and finite
		// is refused.
		LOOM_API float FixedDeltaTime();
		LOOM_API void SetFixedDeltaTime(float seconds);

		// The whole steps seconds covers, taken off it, within what keeps a slow
		// frame from leaving the next further behind. No more than a step is left.
		LOOM_API int TakeSteps(float& seconds);

		#pragma endregion

		#pragma region Raycasts

		// The nearest hit within maxDistance, into hit.
		LOOM_API bool Raycast(const Ray& ray, RaycastHit& hit, float maxDistance = INFINITE_DISTANCE);
		LOOM_API bool Raycast(const glm::vec3& origin, const glm::vec3& direction, RaycastHit& hit, float maxDistance = INFINITE_DISTANCE);

		// Every hit within maxDistance, nearest first.
		LOOM_API std::vector<RaycastHit> RaycastAll(const Ray& ray, float maxDistance = INFINITE_DISTANCE);
		LOOM_API std::vector<RaycastHit> RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance = INFINITE_DISTANCE);

		#pragma endregion
	};
};

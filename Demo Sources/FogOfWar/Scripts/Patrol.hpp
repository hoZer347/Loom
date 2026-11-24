#pragma once

#include "Component.h"

#include "Terrain.hpp"

#include "glm/glm.hpp"

#include <cmath>


namespace FogOfWarScripts
{
	// Walks its GameObject round a circle on the ground, at a height above it,
	// so what it reveals sweeps over the terrain and then leaves it behind.
	struct Patrol : Loom::Component<Patrol>
	{
		void OnUpdate() override
		{
			*m_phase += *m_speed;

			const float x = *m_centreX + std::cos(*m_phase) * *m_radius;
			const float z = *m_centreZ + std::sin(*m_phase) * *m_radius;

			*m_gameObject->transform.position = glm::vec3(x, Terrain::HeightAt(x, z) + *m_lift, z);
		};

	private:
		Loom::Serial<float> m_centreX;
		Loom::Serial<float> m_centreZ;
		Loom::Serial<float> m_radius = 14.0f;
		// Radians a frame.
		Loom::Serial<float> m_speed = 0.008f;
		Loom::Serial<float> m_phase;
		// How far above the ground it stands.
		Loom::Serial<float> m_lift = 0.9f;
	};
};

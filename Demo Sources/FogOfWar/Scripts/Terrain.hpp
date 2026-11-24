#pragma once

#include "Component.h"
#include "Material.h"
#include "Mesh.h"

#include "glm/glm.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>


namespace FogOfWarScripts
{
	// Rolling ground, a grid of squares cut into triangles, centred on the
	// GameObject. Height is a function of where, so what sits on it can find
	// the ground without asking the mesh.
	struct Terrain : Loom::Component<Terrain>
	{
		// How high the ground is at x and z, in the terrain's own space.
		static float HeightAt(float x, float z)
		{
			return SWELL_HEIGHT * std::sin(x * SWELL_X) * std::cos(z * SWELL_Z)
				+ RIPPLE_HEIGHT * std::sin(x * RIPPLE_X + z * RIPPLE_Z);
		};

		void OnAttach() override
		{
			Loom::Material* material = m_gameObject->GetComponent<Loom::Material>();

			if (material == nullptr)
				material = m_gameObject->Attach<Loom::Material>();

			material->SetShaderPath(m_shader);
			material->color = *m_color;

			Loom::Mesh* mesh = m_gameObject->GetComponent<Loom::Mesh>();

			if (mesh == nullptr)
				mesh = m_gameObject->Attach<Loom::Mesh>();

			mesh->material = material;
			Build(*mesh);
		};

	private:
		static constexpr float SWELL_HEIGHT = 0.8f;
		static constexpr float SWELL_X = 0.25f;
		static constexpr float SWELL_Z = 0.2f;
		static constexpr float RIPPLE_HEIGHT = 0.4f;
		static constexpr float RIPPLE_X = 0.6f;
		static constexpr float RIPPLE_Z = 0.5f;

		// How far across a point the slope is measured.
		static constexpr float SLOPE_STEP = 0.05f;

		static constexpr float HALF = 0.5f;
		static constexpr int MIN_CELLS = 1;

		static void Add(std::vector<float>& values, const glm::vec3& point)
		{
			values.insert(values.end(), { point.x, point.y, point.z });
		};

		static glm::vec3 Normal(float x, float z)
		{
			const float dx = HeightAt(x + SLOPE_STEP, z) - HeightAt(x - SLOPE_STEP, z);
			const float dz = HeightAt(x, z + SLOPE_STEP) - HeightAt(x, z - SLOPE_STEP);

			return glm::normalize(glm::vec3(-dx, 2.0f * SLOPE_STEP, -dz));
		};

		void Build(Loom::Mesh& mesh) const
		{
			const int cells = std::max(*m_cells, MIN_CELLS);
			const float cell = *m_size / (float)cells;
			const float start = -*m_size * HALF;

			std::vector<float> vertices{ };
			std::vector<float> normals{ };

			const auto corner =
				[&](int column, int row)
				{
					const float x = start + column * cell;
					const float z = start + row * cell;

					Add(vertices, glm::vec3(x, HeightAt(x, z), z));
					Add(normals, Normal(x, z));
				};

			// Wound so each triangle faces up.
			for (int row = 0; row < cells; row++)
				for (int column = 0; column < cells; column++)
				{
					corner(column, row);
					corner(column, row + 1);
					corner(column + 1, row + 1);

					corner(column, row);
					corner(column + 1, row + 1);
					corner(column + 1, row);
				};

			mesh.m_vertices = vertices;
			mesh.m_normals = normals;
		};

		Loom::Serial<float> m_size = 60.0f;
		Loom::Serial<int> m_cells = 60;
		Loom::Serial<glm::vec3> m_color = glm::vec3(0.35f, 0.5f, 0.28f);
		Loom::Serial<std::string> m_shader = std::string("Assets/Lit.shader");
	};
};

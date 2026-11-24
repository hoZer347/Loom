#pragma once

#include "Component.h"
#include "Material.h"
#include "Mesh.h"

#include "Terrain.hpp"

#include "glm/glm.hpp"
#include "glm/gtc/constants.hpp"

#include <cmath>
#include <string>
#include <vector>


namespace FogOfWarScripts
{
	// Draws a unit cube, or a sphere half a unit across, in a colour, and stands
	// it on the terrain: its height is the ground's where it is, plus a lift.
	// Scaling the GameObject sizes the shape.
	struct Shape : Loom::Component<Shape>
	{
		enum Kind { Cube, Sphere };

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
			mesh->m_vertices = *m_kind == Sphere ? SphereVertices() : CubeVertices();
			mesh->m_normals = *m_kind == Sphere ? SphereNormals(*mesh->m_vertices) : std::vector<float>{ };

			glm::vec3& position = *m_gameObject->transform.position;
			position.y = Terrain::HeightAt(position.x, position.z) + *m_lift;
		};

	private:
		static constexpr int CUBE_FACES = 6;
		static constexpr int FACES_PER_AXIS = 2;
		static constexpr int SPHERE_STACKS = 12;
		static constexpr int SPHERE_SLICES = 24;
		static constexpr float HALF = 0.5f;

		static void Add(std::vector<float>& vertices, const glm::vec3& point)
		{
			vertices.insert(vertices.end(), { point.x, point.y, point.z });
		};

		static void AddQuad(std::vector<float>& vertices, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d)
		{
			for (const glm::vec3& point : { a, b, c, a, c, d })
				Add(vertices, point);
		};

		// Each face looks out along one axis, either way; across and up are the
		// other two, turned so the corners go anticlockwise seen from outside.
		static std::vector<float> CubeVertices()
		{
			std::vector<float> vertices{ };

			for (int face = 0; face < CUBE_FACES; face++)
			{
				const int axis = face / FACES_PER_AXIS;
				const float side = face % FACES_PER_AXIS == 0 ? HALF : -HALF;

				glm::vec3 out(0.0f), across(0.0f), up(0.0f);
				out[axis] = side;
				across[(axis + 1) % glm::vec3::length()] = side;
				up[(axis + 2) % glm::vec3::length()] = HALF;

				AddQuad(vertices, out - across - up, out + across - up, out + across + up, out - across + up);
			};

			return vertices;
		};

		static std::vector<float> SphereVertices()
		{
			std::vector<float> vertices{ };

			const auto at =
				[](int stack, int slice)
				{
					const float down = glm::pi<float>() * stack / SPHERE_STACKS;
					const float around = glm::two_pi<float>() * slice / SPHERE_SLICES;

					return HALF * glm::vec3(
						std::sin(down) * std::cos(around),
						std::cos(down),
						-std::sin(down) * std::sin(around));
				};

			for (int stack = 0; stack < SPHERE_STACKS; stack++)
				for (int slice = 0; slice < SPHERE_SLICES; slice++)
					AddQuad(vertices,
						at(stack, slice),
						at(stack + 1, slice),
						at(stack + 1, slice + 1),
						at(stack, slice + 1));

			return vertices;
		};

		static std::vector<float> SphereNormals(const std::vector<float>& vertices)
		{
			std::vector<float> normals{ };

			for (size_t i = 0; i < vertices.size(); i += glm::vec3::length())
				Add(normals, glm::normalize(glm::vec3(vertices[i], vertices[i + 1], vertices[i + 2])));

			return normals;
		};

		Loom::Serial<Kind> m_kind = Cube;
		Loom::Serial<glm::vec3> m_color = glm::vec3(0.6f);
		Loom::Serial<std::string> m_shader = std::string("Assets/Lit.shader");
		// How far above the ground its middle sits.
		Loom::Serial<float> m_lift = 0.5f;
	};
};

#pragma once

#include "Loom API.h"

#include "Component.h"
#include "Serial.h"
#include "Utilities/AttributeFields.h"
#include "Utilities/Attributes.h"

#include "glm/glm.hpp"

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>


namespace Loom
{
	struct GameObject;
	struct Scene;
	struct Shader;

	#pragma region Revealers

	// A circle on the ground, in world units, that something reveals.
	struct Revealer
	{
		glm::vec2 position{ 0.0f };
		float range = 0.0f;

		bool operator==(const Revealer&) const = default;
	};

	/**
	* Loom::FogOfWarGrid
	* - The revealers of one frame sorted into square cells of the ground, packed
	*   into the floats of a data texture the GPU reads, and read by the CPU
	*   just the same, so what is hidden and what is dark agree exactly
	* - texels, DataWidth to a row, row by row from texel 0: first one per cell,
	*   (first record, record count, 0, 0), then from recordsStart the records,
	*   (x, z, range, 0), each revealer once for every cell its circle, widened
	*   by the margin it was built with, overlaps
	* - A point outside the cells is revealed by nothing, and one inside is
	*   revealed by the records of its own cell alone
	*/
	struct LOOM_API FogOfWarGrid final
	{
		// How many texels wide the data texture is.
		static constexpr int DataWidth = 1024;

		// The most cells across either way, so a wide map keeps a small texture.
		static constexpr int MaxCellsAcross = 32;

		// Sorts the revealers whose range is above zero into cells, each into
		// every cell within margin of its range. With none, there are no cells
		// and a single zero texel.
		static FogOfWarGrid Build(std::span<const Revealer> revealers, float margin = 0.0f);

		// Whether the point, in world x and z, is within range of a revealer.
		bool Reveals(glm::vec2 point) const;

		// GLSL that reads the grid as Reveals does: its uniforms, u_gridOrigin,
		// u_cellSize, u_gridCells, u_recordsStart and the u_agents data texture,
		// and Inside(point, outside), how far the point is inside the nearest
		// range, never below outside.
		static std::string ShaderCode();

		// Rows the texels fill when laid DataWidth to a row.
		int Height() const { return (int)((texels.size() / 4 + DataWidth - 1) / DataWidth); };

		bool operator==(const FogOfWarGrid&) const = default;

		std::vector<float> texels{ 0.0f, 0.0f, 0.0f, 0.0f };

		// The world x and z of the cells' lower corner.
		glm::vec2 origin{ 0.0f };

		float cellSize = 1.0f;
		glm::ivec2 cells{ 0 };

		// The texel the records start at.
		uint32_t recordsStart = 0;
	};

	#pragma endregion

	/**
	* Loom::FogOfWarHost
	* - Covers its GameObject and everything under it with fog while the game
	*   plays: black over the ground, dimmed where something has been, clear
	*   where something is. Drawn after the opaque meshes and before the
	*   transparent ones, flat on the surface they make
	* - Builds the fog from the triangles of every Mesh under it, in its own
	*   space, cut small enough that no edge is longer than Resolution. Whatever
	*   holds a FogOfWarAgent, and what is under it, is left out
	* - Each fog vertex keeps, on the GPU, the most it has ever been inside a
	*   revealer's range, which never goes down, and each pixel reads how far
	*   inside one it is now from the grid itself, so the soft edge is as round
	*   and as sharp as asked however coarse the fog. The GPU updates them once
	*   a frame with nothing read back
	* - Teams are listed one to a line, a name and "reveals" after the ones
	*   whose agents clear the fog. Agents of a team that does not reveal are
	*   hidden unless a revealing agent is in range of them
	* - Distance is on the ground, world x and z
	*/
	struct LOOM_API FogOfWarHost final : Component<FogOfWarHost, "Rendering">
	{
		FogOfWarHost();
		~FogOfWarHost();

		// Gives back what it holds on the GPU.
		void OnDetach() override;

		#pragma region Frame

		// Hides the agents out of sight and brings the fog of the hosts in the
		// scene up to date, before anything is drawn. While scenes do not
		// update, it shows everything instead.
		static void Prepare(Scene& scene);

		// Draws the fog of the hosts in the scene.
		static void DrawAll(Scene& scene);

		// Gives back what every host holds on the GPU, for before the
		// renderer goes.
		static void ReleaseAll();

		#pragma endregion

		#pragma region Teams

		// Whether the team is listed by a host, and whether it is listed with
		// "reveals". The first host that lists it answers.
		bool Lists(const std::string& team) const;
		bool Reveals(const std::string& team) const;

		// The team names this host lists, in order.
		std::vector<std::string> TeamNames() const;

		// Every team named by any host, once each.
		static std::vector<std::string> AllTeamNames();

		// Whether any host says the team reveals. A team no host lists does not.
		static bool TeamReveals(const std::string& team);

		#pragma endregion

		#pragma region Queries

		// How many vertices the fog has, 0 before it is built.
		uint32_t VertexCount() const { return m_vertexCount; };

		// The edge length the fog was cut to, which is the Resolution unless
		// that would have made too many vertices.
		float BuiltResolution() const { return m_builtResolution; };

		// The most vertices a fog holds.
		static constexpr uint32_t MaxVertices = 1000000;

		// The layer on each fog vertex: the most it has been inside a range,
		// as a float raised by Margin() and never below 0, so 0 is unexplored.
		static constexpr uint32_t StateLayer = 4660;
		static constexpr uint32_t StateWords = 1;

		// The built-in shader the fog is drawn with.
		static constexpr char ShaderPath[] = "Loom/Fog.shader";

		#pragma endregion

		#pragma region Fields

		// One team to a line: its name, then "reveals" if its agents clear the fog.
		Serial<MultilineText> teams = MultilineText("Player reveals\nAlly reveals\nNeutral\nEnemy");

		// The longest edge of the fog, in this object's units. Smaller is finer and dearer.
		Serial<float> resolution = 1.0f;

		// How much of the dark is left over ground that has been explored, 0 to 1.
		Serial<float> exploredOpacity = 0.6f;

		// How far in from the edge of a revealer's range the ground fades clear, in world units.
		Serial<float> edge = 1.0f;

		Button<"Rebuild"> rebuild{ [this] { m_rebuild = true; } };

		#pragma endregion

	private:
		struct Team
		{
			std::string name;
			bool reveals = false;
		};

		#pragma region Teams

		const std::vector<Team>& Parsed() const;

		#pragma endregion

		#pragma region Building

		// Builds again when asked to, or when what it was built from has changed.
		void Refresh();

		// What the fog is made from and how: each mesh under here with its
		// vertices' version, indices and place against this, and the resolution.
		std::vector<unsigned long long> Signature(float builtResolution) const;

		// Gives back what this one holds on the GPU.
		void Release();

		#pragma endregion

		#pragma region Frame

		// Whether it is under the scene's root.
		bool In(const Scene& scene) const;

		// Whether it and every GameObject above it are enabled.
		bool Active() const;

		// The longest a fog triangle's side is in the world, the furthest
		// outside a range a vertex can be while a pixel of its triangle is in
		// it, so the most outside one its state tells apart.
		float Margin() const;

		// Sets the vertices' state from the grid, built with at least Margin(),
		// unless nothing would change.
		void Update(const FogOfWarGrid& grid);

		void Draw();

		#pragma endregion

		bool m_rebuild = true;
		bool m_failed = false;

		uint32_t m_kept = 0;
		uint32_t m_pass = 0;
		uint32_t m_texture = 0;
		uint32_t m_vertexCount = 0;
		float m_builtResolution = 0.0f;
		std::vector<unsigned long long> m_signature;

		// What the GPU was last handed, which is not handed over again.
		FogOfWarGrid m_gridHanded;
		glm::mat4 m_modelHanded{ 1.0f };
		float m_marginHanded = 0.0f;
		bool m_stateStale = true;

		mutable std::vector<Team> m_parsed;
		mutable unsigned long long m_parsedVersion = 0;
		mutable bool m_parsedOnce = false;

		static inline std::recursive_mutex s_mutex;
		static inline std::vector<FogOfWarHost*> s_all;

		friend struct FogOfWarAgent;
	};

	/**
	* Loom::FogOfWarAgent
	* - Something a FogOfWarHost's fog answers to: a member of a team, with a
	*   range it reveals around itself if its team reveals
	* - One whose team does not reveal is hidden, with what is under it, unless
	*   a revealing agent is in range of it. Hiding leaves its scripts and
	*   physics alone
	* - A team no host lists does not reveal
	*/
	struct LOOM_API FogOfWarAgent final : Component<FogOfWarAgent, "Rendering">, AttributeOwner
	{
		FogOfWarAgent();
		~FogOfWarAgent();

		void OnDetach() override;

		// The teams the hosts list, for the inspector to pick from.
		std::vector<std::string> GetFieldChoices(const SerializedField& field) override;

		// Whether the team clears the fog, as the hosts' tables say.
		static bool Reveals(const std::string& team) { return FogOfWarHost::TeamReveals(team); };

		// Where the agent is on the ground, world x and z.
		glm::vec2 Ground() const;

		// Whether the agent is hidden now.
		bool IsHiding() const { return m_hiding; };

		#pragma region Fields

		// The name of one of the hosts' teams.
		Serial<std::string> team = std::string("Player");

		// How far it reveals around itself, in world units, if its team reveals.
		Serial<Attribute<float>> range = 8.0f;

		HOZER_ATTRIBUTES(&range);

		#pragma endregion

	private:
		friend struct FogOfWarHost;

		void Hide(bool hide);

		bool m_hiding = false;

		static inline std::vector<FogOfWarAgent*> s_all;
	};
};

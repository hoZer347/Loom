#include "FogOfWar.h"

#include "GameObject.h"

#include <algorithm>
#include <cfloat>
#include <cmath>


namespace Loom
{
	#pragma region Grid

	namespace
	{
		// Floats in a texel.
		constexpr size_t TEXEL_FLOATS = 4;

		glm::ivec2 CellOf(glm::vec2 point, glm::vec2 origin, float cellSize, glm::ivec2 cells)
		{
			return glm::clamp((glm::ivec2)glm::floor((point - origin) / cellSize), glm::ivec2(0), cells - 1);
		};
	};

	FogOfWarGrid FogOfWarGrid::Build(std::span<const Revealer> revealers)
	{
		FogOfWarGrid grid;

		glm::vec2 low(FLT_MAX);
		glm::vec2 high(-FLT_MAX);
		float largest = 0.0f;
		bool any = false;

		for (const Revealer& revealer : revealers)
		{
			if (!(revealer.range > 0.0f))
				continue;

			low = glm::min(low, revealer.position - revealer.range);
			high = glm::max(high, revealer.position + revealer.range);
			largest = std::max(largest, revealer.range);
			any = true;
		};

		if (any)
		{
			const glm::vec2 size = high - low;

			grid.origin = low;
			grid.cellSize = std::max(largest, std::max(size.x, size.y) / (float)MaxCellsAcross);
			grid.cells = glm::max(glm::ivec2(glm::ceil(size / grid.cellSize)), glm::ivec2(1));

			const size_t cellCount = (size_t)grid.cells.x * (size_t)grid.cells.y;
			std::vector<std::vector<uint32_t>> members(cellCount);

			for (uint32_t i = 0; i < revealers.size(); i++)
			{
				const Revealer& revealer = revealers[i];

				if (!(revealer.range > 0.0f))
					continue;

				const glm::ivec2 first = CellOf(revealer.position - revealer.range, grid.origin, grid.cellSize, grid.cells);
				const glm::ivec2 last = CellOf(revealer.position + revealer.range, grid.origin, grid.cellSize, grid.cells);

				for (int z = first.y; z <= last.y; z++)
					for (int x = first.x; x <= last.x; x++)
						members[(size_t)z * (size_t)grid.cells.x + (size_t)x].push_back(i);
			};

			grid.recordsStart = (uint32_t)cellCount;
			grid.texels.assign(cellCount * TEXEL_FLOATS, 0.0f);

			uint32_t records = 0;

			for (size_t cell = 0; cell < cellCount; cell++)
			{
				grid.texels[cell * TEXEL_FLOATS] = (float)records;
				grid.texels[cell * TEXEL_FLOATS + 1] = (float)members[cell].size();

				for (const uint32_t member : members[cell])
				{
					const Revealer& revealer = revealers[member];

					grid.texels.insert(grid.texels.end(), { revealer.position.x, revealer.position.y, revealer.range, 0.0f });
					records++;
				};
			};
		};

		// Whole rows, which is what a data texture is made of.
		const size_t rowFloats = (size_t)DataWidth * TEXEL_FLOATS;

		grid.texels.resize(std::max<size_t>(1, (grid.texels.size() + rowFloats - 1) / rowFloats) * rowFloats, 0.0f);

		return grid;
	};

	bool FogOfWarGrid::Reveals(glm::vec2 point) const
	{
		const glm::vec2 local = (point - origin) / cellSize;

		if (cells.x <= 0 || cells.y <= 0 || local.x < 0.0f || local.y < 0.0f)
			return false;

		const glm::ivec2 cell = (glm::ivec2)glm::floor(local);

		if (cell.x >= cells.x || cell.y >= cells.y)
			return false;

		const size_t index = (size_t)cell.y * (size_t)cells.x + (size_t)cell.x;
		const size_t first = (size_t)recordsStart + (size_t)texels[index * TEXEL_FLOATS];
		const size_t count = (size_t)texels[index * TEXEL_FLOATS + 1];

		for (size_t i = 0; i < count; i++)
		{
			const float* record = texels.data() + (first + i) * TEXEL_FLOATS;

			if (record[2] - glm::distance(point, glm::vec2(record[0], record[1])) > 0.0f)
				return true;
		};

		return false;
	};

	#pragma endregion

	#pragma region Agent

	FogOfWarAgent::FogOfWarAgent()
	{
		std::scoped_lock lock{ FogOfWarHost::s_mutex };
		s_all.push_back(this);
	};

	FogOfWarAgent::~FogOfWarAgent()
	{
		std::scoped_lock lock{ FogOfWarHost::s_mutex };
		std::erase(s_all, this);
	};

	void FogOfWarAgent::OnDetach()
	{
		std::scoped_lock lock{ FogOfWarHost::s_mutex };
		Hide(false);
	};

	std::vector<std::string> FogOfWarAgent::GetFieldChoices(const SerializedField& field)
	{
		if (field.data != &*std::as_const(team))
			return { };

		return FogOfWarHost::AllTeamNames();
	};

	glm::vec2 FogOfWarAgent::Ground() const
	{
		if (m_gameObject == nullptr)
			return glm::vec2(0.0f);

		const glm::vec4 world = m_gameObject->WorldMatrix()[3];

		return glm::vec2(world.x, world.z);
	};

	void FogOfWarAgent::Hide(bool hide)
	{
		if (m_hiding == hide)
			return;

		m_hiding = hide;

		if (m_gameObject != nullptr)
			m_gameObject->SetHidden(hide);
	};

	#pragma endregion
};

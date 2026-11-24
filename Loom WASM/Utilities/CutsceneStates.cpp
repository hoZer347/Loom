#include "CutsceneStates.h"

#include "Clock.h"
#include "SpeedManager.h"
#include "StateMachine.h"

#include "GameObject.h"
#include "Input.h"

#include <algorithm>
#include <cmath>
#include <utility>


namespace Loom
{
	namespace
	{
		// How much faster a cutscene runs while Tab is held.
		constexpr float FAST_FORWARD = 2.0f;

		// How close a zoom has to come to its height to count as there.
		constexpr float ZOOM_TOLERANCE = 0.01f;

		// Space or Escape, once, so the press is spent and the next state does not see it.
		bool Skipped()
		{
			return Input::GetKeyDown(Key::Space)
				|| Input::GetKeyDown(Key::Escape);
		};

		float Pace()
		{
			return Input::GetKey(Key::Tab)
				? FAST_FORWARD
				: 1.0f;
		};

		// The rig a state was given, or else the one in its machine's scene.
		CutsceneCamera* RigFor(
			CutsceneCamera* given,
			GameObject* machineObject)
		{
			if (given)
				return given;

			return machineObject
				? CutsceneCamera::Of(*machineObject)
				: nullptr;
		};
	};

	#pragma region St_Cs_FocusOn

	void St_Cs_FocusOn::OnEnter(StateBase* lastState)
	{
		m_done = false;

		CutsceneCamera* const rig = RigFor(camera, gameObject);

		if (target == nullptr)
		{
			// Proceeding inside OnEnter is not allowed, so it goes next frame.
			m_remaining = 0.0f;

			return;
		};

		if (rig)
			rig->FocusOn(WorldPosition(*target));

		m_remaining = duration;
	};

	void St_Cs_FocusOn::OnUpdate()
	{
		if (m_done)
			return;

		if (Skipped())
		{
			Skip();

			return;
		};

		m_remaining -= Time::DeltaTime() * Pace();

		if (m_remaining <= 0.0f)
		{
			m_done = true;
			Proceed();
		};
	};

	void St_Cs_FocusOn::Skip()
	{
		m_done = true;
		Proceed();
	};

	#pragma endregion

	#pragma region St_Cs_ZoomTo

	void St_Cs_ZoomTo::OnEnter(StateBase* lastState)
	{
		m_done = false;

		if (CutsceneCamera* const rig = RigFor(camera, gameObject))
			rig->Take();
	};

	void St_Cs_ZoomTo::OnUpdate()
	{
		if (m_done)
			return;

		if (Skipped())
		{
			Skip();

			return;
		};

		CutsceneCamera* const rig = RigFor(camera, gameObject);

		if (rig == nullptr)
		{
			m_done = true;
			Proceed();

			return;
		};

		const float step = speed * Pace() * Time::DeltaTime();
		const float height = rig->ZoomHeight();
		const float toGo = targetHeight - height;

		rig->SetZoomHeight(std::abs(toGo) <= step
			? targetHeight
			: height + std::copysign(step, toGo));

		if (std::abs(rig->ZoomHeight() - targetHeight) <= ZOOM_TOLERANCE)
		{
			rig->SetZoomHeight(targetHeight);
			m_done = true;
			Proceed();
		};
	};

	void St_Cs_ZoomTo::Skip()
	{
		if (CutsceneCamera* const rig = RigFor(camera, gameObject))
			rig->SetZoomHeight(targetHeight);

		m_done = true;
		Proceed();
	};

	#pragma endregion

	#pragma region CutscenePath

	void CutscenePath::Add(
		GameObject* object,
		std::vector<glm::vec3> waypoints,
		float speed)
	{
		entries.push_back({ { object }, speed, std::move(waypoints) });
	};

	void CutscenePath::Add(
		std::vector<GameObject*> objects,
		std::vector<glm::vec3> waypoints,
		float speed)
	{
		entries.push_back({ std::move(objects), speed, std::move(waypoints) });
	};

	void CutscenePath::OnEnter(StateBase* lastState)
	{
		m_deferComplete = false;
		m_walkers.clear();

		if (mode == CutscenePathMode::Simultaneous)
		{
			for (const CutscenePathEntry& entry : entries)
			{
				std::vector<Walker> walkers = WalkersOf(entry);

				m_walkers.insert(m_walkers.end(), walkers.begin(), walkers.end());
			};

			m_entry = entries.size();
			m_deferComplete = m_walkers.empty();

			return;
		};

		Start(0);
	};

	void CutscenePath::OnUpdate()
	{
		// Every way to finish lands here rather than in OnEnter, which may not proceed.
		if (m_deferComplete)
		{
			m_deferComplete = false;
			Proceed();

			return;
		};

		if (Skipped())
		{
			Skip();

			return;
		};

		const float scale = Pace();

		for (Walker& walker : m_walkers)
			Walk(walker, scale);

		std::erase_if(
			m_walkers,
			[](const Walker& walker) { return walker.next >= walker.path.size(); });

		if (!m_walkers.empty())
			return;

		if (mode == CutscenePathMode::Sequential)
			Start(m_entry + 1);
		else
			m_deferComplete = true;
	};

	void CutscenePath::OnExit(StateBase* nextState)
	{
		m_walkers.clear();
	};

	void CutscenePath::Skip()
	{
		for (const Walker& walker : m_walkers)
			SetWorldPosition(*walker.object, walker.path.back());

		m_walkers.clear();

		for (size_t entry = m_entry + 1; entry < entries.size(); entry++)
			for (const Walker& walker : WalkersOf(entries[entry]))
				SetWorldPosition(*walker.object, walker.path.back());

		m_entry = entries.size();
		m_deferComplete = true;
	};

	GameObject* CutscenePath::Leading() const
	{
		return m_walkers.empty()
			? nullptr
			: m_walkers.front().object;
	};

	// The first entry from entry on with anyone to walk, or done past the last.
	void CutscenePath::Start(size_t entry)
	{
		for (m_entry = entry; m_entry < entries.size(); m_entry++)
		{
			m_walkers = WalkersOf(entries[m_entry]);

			if (!m_walkers.empty())
				return;
		};

		m_deferComplete = true;
	};

	void CutscenePath::Walk(
		Walker& walker,
		float scale) const
	{
		const glm::vec3 position = WorldPosition(*walker.object);
		const glm::vec3& goal = walker.path[walker.next];
		const glm::vec3 moved = SpeedManager::MoveTowards(
			position,
			goal,
			walker.speed * scale * Time::DeltaTime());

		SetWorldPosition(*walker.object, moved);

		if (moved == goal)
			walker.next++;
	};

	std::vector<CutscenePath::Walker> CutscenePath::WalkersOf(const CutscenePathEntry& entry) const
	{
		std::vector<Walker> walkers{ };

		if (entry.waypoints.empty())
			return walkers;

		const float speed = entry.speed > 0.0f
			? entry.speed
			: DEFAULT_SPEED;

		for (GameObject* const object : entry.objects)
		{
			if (object == nullptr)
				continue;

			const glm::vec3 start = WorldPosition(*object);
			Walker walker{ object, { }, 0, speed };

			walker.path.reserve(entry.waypoints.size());

			for (const glm::vec3& waypoint : entry.waypoints)
				walker.path.push_back(Resolve(waypoint, start));

			walkers.push_back(std::move(walker));
		};

		return walkers;
	};

	#pragma endregion

	#pragma region St_Cs_PathTo

	glm::vec3 St_Cs_PathTo::Resolve(
		const glm::vec3& waypoint,
		const glm::vec3& start) const
	{
		return waypoint;
	};

	#pragma endregion

	#pragma region St_Cs_RelativePathTo

	void St_Cs_RelativePathTo::OnEnter(StateBase* lastState)
	{
		CutscenePath::OnEnter(lastState);

		if (!trackCamera)
			return;

		if (CutsceneCamera* const rig = RigFor(camera, gameObject))
			rig->Take();
	};

	void St_Cs_RelativePathTo::OnUpdate()
	{
		CutscenePath::OnUpdate();

		if (!trackCamera)
			return;

		CutsceneCamera* const rig = RigFor(camera, gameObject);
		GameObject* const leading = Leading();

		if (rig && leading)
			rig->FocusOn(WorldPosition(*leading), true);
	};

	glm::vec3 St_Cs_RelativePathTo::Resolve(
		const glm::vec3& waypoint,
		const glm::vec3& start) const
	{
		return start + waypoint;
	};

	#pragma endregion
};

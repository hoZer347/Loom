#pragma once

#include "CutsceneCamera.h"
#include "Loom API.h"
#include "State.h"

#include "glm/glm.hpp"

#include <string>
#include <vector>


namespace Loom
{
	struct GameObject;

	/// Cutscene states, from Vanguards. Each runs alone or as one of a parallel set,
	/// enters afresh each time so one can be replayed, and takes the same keys: Tab
	/// runs it at double speed, and Space or Escape skips to its end.

	/// Pans the cutscene camera's focal point to target, then proceeds after duration.
	/// The zoom is left as it is.
	struct LOOM_API St_Cs_FocusOn final : StateOf<StateMachineBase>
	{
		GameObject* target = nullptr;
		float duration = 0.5f;

		/// The rig it pans, or null for the one in the machine's scene.
		CutsceneCamera* camera = nullptr;

		std::string Name() const override { return "St_Cs_FocusOn"; };

		void OnEnter(StateBase* lastState) override;

		void OnUpdate() override;

		void Skip();

	private:
		float m_remaining = 0.0f;
		bool m_done = false;
	};

	/// Moves the cutscene camera to targetHeight above its focal point at speed, then
	/// proceeds.
	struct LOOM_API St_Cs_ZoomTo final : StateOf<StateMachineBase>
	{
		float targetHeight = 10.0f;
		float speed = 5.0f;

		/// The rig it zooms, or null for the one in the machine's scene.
		CutsceneCamera* camera = nullptr;

		std::string Name() const override { return "St_Cs_ZoomTo"; };

		void OnEnter(StateBase* lastState) override;

		void OnUpdate() override;

		void Skip();

	private:
		CutsceneCamera* m_rig = nullptr;
		bool m_done = false;
	};

	/// How a cutscene path walks its entries: all at once, or one after another in the
	/// order they were added, the objects within each together.
	enum struct CutscenePathMode
	{
		Simultaneous,
		Sequential,
	};

	/// Objects that walk the same waypoints at a speed.
	struct CutscenePathEntry
	{
		std::vector<GameObject*> objects{ };
		float speed = 5.0f;
		std::vector<glm::vec3> waypoints{ };
	};

	/// Walks objects along waypoints and proceeds once they are all at the end. What a
	/// waypoint means is up to the state deriving it.
	struct LOOM_API CutscenePath : StateOf<StateMachineBase>
	{
		static constexpr float DEFAULT_SPEED = 5.0f;

		CutscenePathMode mode = CutscenePathMode::Simultaneous;
		std::vector<CutscenePathEntry> entries{ };

		void Add(
			GameObject* object,
			std::vector<glm::vec3> waypoints,
			float speed = DEFAULT_SPEED);

		void Add(
			std::vector<GameObject*> objects,
			std::vector<glm::vec3> waypoints,
			float speed = DEFAULT_SPEED);

		void OnEnter(StateBase* lastState) override;

		void OnUpdate() override;

		void OnExit(StateBase* nextState) override;

		/// Puts every object at the end of its path, and proceeds next frame.
		void Skip();

	protected:
		/// Where waypoint lies for an object that stood at start when the state entered.
		virtual glm::vec3 Resolve(
			const glm::vec3& waypoint,
			const glm::vec3& start) const = 0;

		/// The first object still walking, or null.
		GameObject* Leading() const;

	private:
		struct Walker
		{
			GameObject* object = nullptr;
			std::vector<glm::vec3> path{ };
			size_t next = 0;
			float speed = 0.0f;
		};

		void Start(size_t entry);
		void Walk(Walker& walker, float scale) const;
		std::vector<Walker> WalkersOf(const CutscenePathEntry& entry) const;

		std::vector<Walker> m_walkers{ };
		size_t m_entry = 0;
		bool m_deferComplete = false;
	};

	/// Walks objects along waypoints in world space.
	struct LOOM_API St_Cs_PathTo final : CutscenePath
	{
		std::string Name() const override { return "St_Cs_PathTo"; };

	protected:
		glm::vec3 Resolve(
			const glm::vec3& waypoint,
			const glm::vec3& start) const override;
	};

	/// Walks objects along waypoints given as offsets from where each stood when the
	/// state entered. trackCamera keeps the cutscene camera over the first one walking.
	struct LOOM_API St_Cs_RelativePathTo final : CutscenePath
	{
		bool trackCamera = false;

		/// The rig it tracks with, or null for the one in the machine's scene.
		CutsceneCamera* camera = nullptr;

		std::string Name() const override { return "St_Cs_RelativePathTo"; };

		void OnEnter(StateBase* lastState) override;

		void OnUpdate() override;

	protected:
		glm::vec3 Resolve(
			const glm::vec3& waypoint,
			const glm::vec3& start) const override;

	private:
		CutsceneCamera* m_rig = nullptr;
	};
};

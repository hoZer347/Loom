#pragma once

#include "Component.h"
#include "Loom API.h"
#include "Serial.h"

#include "glm/glm.hpp"


namespace Loom
{
	struct Camera;
	struct GameObject;

	/// Where an object sits in the world, and moving it there through its parents.
	LOOM_API glm::vec3 WorldPosition(const GameObject& object);
	LOOM_API void SetWorldPosition(GameObject& object, const glm::vec3& position);

	/// A Camera's cutscene rig: the camera looks at a focal point from a fixed offset,
	/// and the focal point eases after where the cutscene states point it.
	///
	/// Idle until a cutscene state takes it, which reads the focal point and offset off
	/// the camera as it stands, so the view does not jump. It keeps easing once that
	/// state is over, so a pan ends where it was sent.
	struct LOOM_API CutsceneCamera final : Component<CutsceneCamera, "Rendering">
	{
		#pragma region Rig

		/// Hands the camera to the cutscene. Taking it again keeps the rig as it is.
		void Take();

		bool IsTaken() const { return m_taken; };

		/// Eases the focal point to point. keepY leaves its height as it is.
		void FocusOn(
			const glm::vec3& point,
			bool keepY = false);

		/// The camera's height above the focal point.
		float ZoomHeight() const { return m_offset.y; };

		/// Moves the camera along its line to the focal point until it is height above it.
		void SetZoomHeight(float height);

		const glm::vec3& FocalPoint() const { return m_focalPoint; };

		const glm::vec3& FocalTarget() const { return m_focalTarget; };

		/// The rig on the scene object is in, or null when it has none.
		static CutsceneCamera* Of(GameObject& object);

		#pragma endregion

		#pragma region Frame

		void OnUpdate() override;

		#pragma endregion

		#pragma region Fields

		/// Seconds the focal point takes to settle on where it was sent.
		Serial<float> focalSmoothTime = 0.25f;

		#pragma endregion

	private:
		#pragma region Rig

		void Sync();
		void Apply();
		Camera* View() const;

		#pragma endregion

		glm::vec3 m_focalPoint{ 0.0f };
		glm::vec3 m_focalTarget{ 0.0f };
		glm::vec3 m_focalVelocity{ 0.0f };
		glm::vec3 m_offset{ 0.0f };
		bool m_taken = false;
	};
};

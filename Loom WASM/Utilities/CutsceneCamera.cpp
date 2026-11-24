#include "CutsceneCamera.h"

#include "Clock.h"

#include "Camera.h"
#include "GameObject.h"

#include <algorithm>
#include <cmath>


namespace Loom
{
	namespace
	{
		// The shortest settle SmoothDamp takes, so a zero time does not divide by it.
		constexpr float LEAST_SMOOTH_TIME = 1e-4f;

		// SmoothDamp's spring: critically damped, settling in about smoothTime, with
		// its exponential decay taken from a cubic that holds at any frame length.
		constexpr float SPRING_RATE = 2.0f;
		constexpr float DECAY_SQUARE = 0.48f;
		constexpr float DECAY_CUBE = 0.235f;

		// A ray this close to the ground plane's level never reaches it.
		constexpr float PARALLEL = 1e-6f;

		// Unity's Vector3.SmoothDamp, which Vanguards' camera eased its focal point by.
		glm::vec3 SmoothDamp(
			const glm::vec3& current,
			const glm::vec3& target,
			glm::vec3& velocity,
			float smoothTime,
			float deltaTime)
		{
			if (deltaTime <= 0.0f)
				return current;

			const float omega = SPRING_RATE / std::max(LEAST_SMOOTH_TIME, smoothTime);
			const float x = omega * deltaTime;
			const float decay = 1.0f / (1.0f + x + DECAY_SQUARE * x * x + DECAY_CUBE * x * x * x);
			const glm::vec3 change = current - target;
			const glm::vec3 temp = (velocity + omega * change) * deltaTime;

			velocity = (velocity - omega * temp) * decay;

			glm::vec3 output = target + (change + temp) * decay;

			if (glm::dot(target - current, output - target) > 0.0f)
			{
				output = target;
				velocity = glm::vec3(0.0f);
			};

			return output;
		};
	};

	glm::vec3 WorldPosition(const GameObject& object)
	{
		return glm::vec3(object.WorldMatrix()[3]);
	};

	void SetWorldPosition(GameObject& object, const glm::vec3& position)
	{
		const GameObject* parent = object.GetParent();

		object.transform.position = parent
			? glm::vec3(glm::inverse(parent->WorldMatrix()) * glm::vec4(position, 1.0f))
			: position;
	};

	#pragma region Rig

	void CutsceneCamera::Take()
	{
		if (m_taken)
			return;

		Sync();

		m_taken = true;
	};

	void CutsceneCamera::FocusOn(
		const glm::vec3& point,
		bool keepY)
	{
		Take();

		m_focalTarget = point;

		if (keepY)
			m_focalTarget.y = m_focalPoint.y;
	};

	void CutsceneCamera::SetZoomHeight(float height)
	{
		Take();

		// A camera level with its focal point has no line down to it, so it rises to one.
		if (m_offset.y > 0.0f)
			m_offset *= height / m_offset.y;
		else
			m_offset.y = height;

		Apply();
	};

	CutsceneCamera* CutsceneCamera::Of(GameObject& object)
	{
		GameObject* root = &object;

		while (root->GetParent())
			root = root->GetParent();

		return root->FindComponent<CutsceneCamera>();
	};

	// Where the camera is looking: its target when it aims at one, or else where its
	// view meets the ground, as Vanguards' rig found the map under it, and the camera
	// turns to aim at that.
	void CutsceneCamera::Sync()
	{
		const glm::mat4 world = m_gameObject->WorldMatrix();
		const glm::vec3 eye = glm::vec3(world[3]);
		const glm::vec3 forward = -glm::vec3(world[2]);
		const bool meetsGround = std::abs(forward.y) > PARALLEL
			&& eye.y / -forward.y > 0.0f;
		const glm::vec3 ground = meetsGround
			? eye + forward * (eye.y / -forward.y)
			: glm::vec3(eye.x, 0.0f, eye.z);
		Camera* const camera = View();

		if (camera == nullptr)
			m_focalPoint = ground;
		else
		{
			if (!camera->lookAtTarget && meetsGround)
				camera->target = ground;

			// Aims ahead at the target's distance, so one off the view is not looked round at.
			camera->SetLookAtTarget(true);
			m_focalPoint = camera->target;
		};

		m_focalTarget = m_focalPoint;
		m_focalVelocity = glm::vec3(0.0f);
		m_offset = eye - m_focalPoint;
	};

	void CutsceneCamera::Apply()
	{
		SetWorldPosition(*m_gameObject, m_focalPoint + m_offset);

		if (Camera* const camera = View())
			camera->target = m_focalPoint;
	};

	Camera* CutsceneCamera::View() const
	{
		return m_gameObject->GetComponent<Camera>();
	};

	#pragma endregion

	#pragma region Frame

	void CutsceneCamera::OnUpdate()
	{
		if (!m_taken)
			return;

		m_focalPoint = SmoothDamp(
			m_focalPoint,
			m_focalTarget,
			m_focalVelocity,
			focalSmoothTime,
			Time::DeltaTime());

		Apply();
	};

	#pragma endregion
};

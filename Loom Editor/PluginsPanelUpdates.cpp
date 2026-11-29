#include "PluginsPanel.h"

#include "EditorTheme.h"
#include "HiddenProcess.h"

#include "imgui.h"

#include <algorithm>
#include <utility>


namespace Loom
{
	namespace
	{
#ifdef _WIN32
		constexpr bool can_build = true;
#else
		constexpr bool can_build = false;
#endif

		// How many lines of a failed update's output the tooltip keeps.
		constexpr size_t tooltip_lines = 12;

		constexpr const char* waiting_text = "Waiting";
		constexpr const char* failed_text = "Failed";
		constexpr const char* update_button = "Update";
		constexpr const char* behind_failed = "Could not fast-forward, so its local commits build as they are";
		constexpr const char* build_needs_windows = "Building plugins needs Windows";
	};

	#pragma region Drawing

	void PluginsPanel::DrawUpdate(const Plugins::Plugin& plugin, const Callbacks& callbacks)
	{
		const std::string key = PluginUpdates::KeyOf(plugin);

		if (m_running && m_running->target == key)
		{
			ImGui::TextDisabled("%s", LastLine().c_str());
			return;
		};

		if (IsUpdating(key))
		{
			ImGui::TextDisabled("%s", waiting_text);
			return;
		};

		if (const auto failure = m_updateFailures.find(key); failure != m_updateFailures.end())
		{
			ImGui::TextColored(EditorTheme::ErrorText, "%s", failed_text);
			ImGui::SetItemTooltip("%s", failure->second.c_str());
		}
		else if (const std::optional<Plugins::Freshness> freshness = m_updates.Find(plugin))
			if (const std::string reason = Plugins::UpdateReason(*freshness); !reason.empty())
				ImGui::TextColored(EditorTheme::WarningText, "%s", reason.c_str());

		if (!HasUpdate(plugin))
			return;

		ImGui::SameLine();

		if (ImGui::Button(update_button))
			Update(plugin, callbacks);
	};

	#pragma endregion

	#pragma region Updates

	bool PluginsPanel::HasUpdate(const Plugins::Plugin& plugin) const
	{
		if (!can_build || plugin.source.empty())
			return false;

		const std::optional<Plugins::Freshness> freshness = m_updates.Find(plugin);
		std::error_code code;

		return freshness
			&& !Plugins::UpdateReason(*freshness).empty()
			&& std::filesystem::exists(plugin.source / Plugins::build_script, code);
	};

	bool PluginsPanel::IsUpdating(const std::string& key) const
	{
		return (m_running && m_running->target == key)
			|| std::ranges::any_of(m_jobs, [&key](const Job& job) { return job.target == key; });
	};

	bool PluginsPanel::AnyUpdate() const
	{
		return std::ranges::any_of(m_installed, [this](const Plugins::Plugin& plugin)
		{
			return HasUpdate(plugin) && !IsUpdating(PluginUpdates::KeyOf(plugin));
		});
	};

	void PluginsPanel::Update(const Plugins::Plugin& plugin, const Callbacks& callbacks)
	{
		const std::string key = PluginUpdates::KeyOf(plugin);
		const std::optional<Plugins::Freshness> freshness = m_updates.Find(plugin);
		const std::string pull = freshness && freshness->behind > 0 ? Plugins::PullCommand(plugin.source) : std::string();
		const std::string build = Plugins::BuildCommand(plugin.source, callbacks.engineRoot(), callbacks.userFolder());

		m_updateFailures.erase(key);

		Enqueue({
			"Updating " + plugin.name,
			[pull, build](const Report& report, const std::atomic<bool>& abort)
			{
				if (!pull.empty() && !HiddenProcess::Run(pull, report, &abort))
					report(behind_failed);

				if (build.empty())
				{
					report(build_needs_windows);
					return false;
				};

				return HiddenProcess::Run(build, report, &abort);
			},
			[this, plugin, key](bool succeeded, const Callbacks& finished)
			{
				if (succeeded)
					ReloadPlugin(plugin, finished);
				else
				{
					m_updateFailures[key] = FailureLines();
					Fail("Updating " + plugin.name + " failed: " + LastLine());
				};

				m_updates.Check({ plugin });
			},
			key });
	};

	void PluginsPanel::UpdateAll(const Callbacks& callbacks)
	{
		const std::vector<Plugins::Plugin> plugins = m_installed;

		for (const Plugins::Plugin& plugin : plugins)
			if (HasUpdate(plugin) && !IsUpdating(PluginUpdates::KeyOf(plugin)))
				Update(plugin, callbacks);
	};

	void PluginsPanel::ReloadPlugin(const Plugins::Plugin& plugin, const Callbacks& callbacks)
	{
		Rescan(callbacks);

		if (plugin.user)
		{
			callbacks.close(plugin.library);
			callbacks.open(plugin.library);
		};

		if (plugin.project)
		{
			callbacks.setProjectExtensions({ });
			callbacks.setProjectExtensions(ProjectExtensions(callbacks));
		};
	};

	std::string PluginsPanel::LastLine() const
	{
		const std::lock_guard<std::mutex> lock(m_mutex);

		return m_lines.empty() ? std::string() : m_lines.back();
	};

	std::string PluginsPanel::FailureLines() const
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		const size_t first = m_lines.size() > tooltip_lines ? m_lines.size() - tooltip_lines : 0;
		std::string text;

		for (size_t i = first; i < m_lines.size(); ++i)
			text += (text.empty() ? "" : "\n") + m_lines[i];

		return text;
	};

	#pragma endregion
};

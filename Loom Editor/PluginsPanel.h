#pragma once

#include "PluginUpdates.h"
#include "Plugins.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>


namespace ImGui
{
	class FileBrowser;
};

namespace Loom
{
	/**
	* Loom::PluginsPanel
	* - The Plugins panel: the extensions installed, with a Project checkbox
	*   for each, and the catalogue of ones to download
	* - The Update column says which plugins are out of date and why, and
	*   updates them: pull when behind, rebuild, reload
	* - Downloads, builds, installs, updates and removals run one at a time on a worker
	*   thread. ApplyQueued takes the result of one that finished and loads or
	*   frees libraries, between frames, never inside ImGui's frame
	*/
	struct PluginsPanel final
	{
		struct Callbacks
		{
			// Where user plugins live.
			std::function<std::filesystem::path()> userFolder;

			// The open project's .loomproject, empty with none open.
			std::function<std::filesystem::path()> projectFile;
			std::function<std::string()> engineRoot;

			// Loads and frees a library of the user folder.
			std::function<void(const std::filesystem::path& library)> open;
			std::function<void(const std::filesystem::path& library)> close;

			// Gives the editor the open project's extension files, as its file now names them.
			std::function<void(const std::vector<std::string>& files)> setProjectExtensions;

			// Rebuilds the open project's scripts, after an install script changed its files.
			std::function<void()> compileScripts;
		};

		PluginsPanel();
		PluginsPanel(const PluginsPanel&) = delete;
		PluginsPanel& operator=(const PluginsPanel&) = delete;
		~PluginsPanel();

		void Draw(bool* open, const Callbacks& callbacks);

		// Finishes the job that ended, starts the next, and does what Draw queued.
		// Outside ImGui's frame, as it may load and free libraries.
		void ApplyQueued(const Callbacks& callbacks);

		bool IsBusy() const;

	private:
		static constexpr size_t repository_size = 512;

		using Report =std::function<void(const std::string& line)>;
		using Operation = std::function<void(const Callbacks& callbacks)>;

		struct Job
		{
			std::string title;

			// On the worker thread; true when it succeeded.
			std::function<bool(const Report& report, const std::atomic<bool>& abort)> work;

			// On the main thread, between frames, once work has ended.
			std::function<void(bool succeeded, const Callbacks& callbacks)> done;

			// The plugin an update job is for, by PluginUpdates::KeyOf; empty for any other job.
			std::string target;
		};

		#pragma region Drawing

		void DrawStatus();
		void DrawUpdate(const Plugins::Plugin& plugin, const Callbacks& callbacks);
		void DrawInstalled(const Callbacks& callbacks);
		void DrawBrowse(const Callbacks& callbacks);
		void DrawDialogs(const Callbacks& callbacks);

		#pragma endregion

		#pragma region Actions

		void Rescan(const Callbacks& callbacks);
		void Fail(const std::string& message);
		const Plugins::Plugin* Downloaded(const std::string& name) const;
		void AddLibrary(const std::filesystem::path& library, const Callbacks& callbacks);
		void Build(const std::filesystem::path& source, const Callbacks& callbacks);
		void Download(const std::string& repository, const std::string& name, const Callbacks& callbacks);
		void Remove(const Plugins::Plugin& plugin, const Callbacks& callbacks);
		void SetInProject(const Plugins::Plugin& plugin, bool enable, const Callbacks& callbacks);
		void EditProject(const Plugins::Plugin& plugin, bool enable, const Callbacks& callbacks);
		void Reload(const std::filesystem::path& source, const Callbacks& callbacks);
		std::vector<std::string> ProjectExtensions(const Callbacks& callbacks) const;

		#pragma endregion

		#pragma region Updates

		bool HasUpdate(const Plugins::Plugin& plugin) const;
		bool IsUpdating(const std::string& key) const;
		bool AnyUpdate() const;
		void Update(const Plugins::Plugin& plugin, const Callbacks& callbacks);
		void UpdateAll(const Callbacks& callbacks);
		void ReloadPlugin(const Plugins::Plugin& plugin, const Callbacks& callbacks);
		std::string LastLine() const;
		std::string FailureLines() const;

		#pragma endregion

		#pragma region Jobs

		void Enqueue(Job job);
		void Start(Job job);
		void Finish(const Callbacks& callbacks);

		#pragma endregion

		#pragma region State

		std::unique_ptr<ImGui::FileBrowser> m_library;
		std::unique_ptr<ImGui::FileBrowser> m_sourceFolder;

		std::vector<Plugins::Plugin> m_installed{ };
		std::vector<Plugins::Listing> m_catalogue{ };
		char m_repository[repository_size]{ };

		// The frame the panel last drew on, so it scans again when it comes back.
		int m_frame = -2;
		bool m_stale = true;

		std::optional<Plugins::Plugin> m_removing{ };
		bool m_askRemove = false;
		std::string m_failure;

		PluginUpdates m_updates;

		// An update's last output lines by plugin key, kept until that plugin updates again.
		std::map<std::string, std::string> m_updateFailures{ };

		std::deque<Job> m_jobs{ };
		std::optional<Job> m_running{ };
		std::vector<Operation> m_queued{ };

		std::thread m_thread;
		std::atomic<bool> m_finished{ false };

		// Set on destruction, so a job's commands end instead of being waited for.
		std::atomic<bool> m_abort{ false };
		bool m_succeeded = false;

		mutable std::mutex m_mutex;
		std::vector<std::string> m_lines{ };

		#pragma endregion
	};
};

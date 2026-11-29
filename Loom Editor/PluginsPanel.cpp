#include "PluginsPanel.h"

#include "EditorIcons.h"
#include "EditorTheme.h"
#include "HiddenProcess.h"

#include "imgui.h"
#include "imfilebrowser.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>


namespace Loom
{
	namespace
	{
#ifdef _WIN32
		constexpr const char* library_extension = ".dll";
		constexpr bool can_build = true;
#else
		constexpr const char* library_extension = ".so";
		constexpr bool can_build = false;
#endif

		constexpr const char* add_popup = "##add";
		constexpr const char* remove_popup = "Remove Plugin###removePlugin";

		// How many lines of a failed job's output go to the console, and how many the panel keeps.
		constexpr size_t failure_lines = 20;
		constexpr size_t kept_lines = 200;

		constexpr int installed_columns = 4;
		constexpr int browse_columns = 2;

		bool SameName(const std::string& a, const std::string& b)
		{
			return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
		};

		bool SameFolder(const std::filesystem::path& a, const std::filesystem::path& b)
		{
			std::error_code code;

			return !a.empty() && !b.empty() && std::filesystem::equivalent(a, b, code);
		};

		std::string ReadText(const std::filesystem::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			std::ostringstream text;

			text << in.rdbuf();

			return text.str();
		};

		bool WriteText(const std::filesystem::path& file, const std::string& text)
		{
			std::ofstream out(file, std::ios::binary);

			out << text;

			return (bool)out;
		};

		float ButtonWidth(const char* label)
		{
			return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
		};
	};

	PluginsPanel::PluginsPanel()
		: m_library(std::make_unique<ImGui::FileBrowser>(ImGuiFileBrowserFlags_CloseOnEsc))
		, m_sourceFolder(std::make_unique<ImGui::FileBrowser>(ImGuiFileBrowserFlags_SelectDirectory | ImGuiFileBrowserFlags_CloseOnEsc))
	{
		m_library->SetTitle("Add a Plugin Library");
		m_library->SetTypeFilters({ library_extension });
		m_sourceFolder->SetTitle("Plugin Source Folder");
	};

	PluginsPanel::~PluginsPanel()
	{
		m_abort = true;

		if (m_thread.joinable())
			m_thread.join();
	};

	bool PluginsPanel::IsBusy() const
	{
		return m_running.has_value() || !m_jobs.empty() || !m_queued.empty();
	};

	#pragma region Drawing

	void PluginsPanel::Draw(bool* open, const Callbacks& callbacks)
	{
		if (ImGui::Begin(EditorPanels::Plugins, open))
		{
			const int frame = ImGui::GetFrameCount();

			if (m_stale || frame - m_frame > 1)
				Rescan(callbacks);

			m_frame = frame;

			DrawStatus();

			if (ImGui::BeginTabBar("##plugins"))
			{
				if (ImGui::BeginTabItem("Installed"))
				{
					DrawInstalled(callbacks);
					ImGui::EndTabItem();
				};

				if (ImGui::BeginTabItem("Browse"))
				{
					DrawBrowse(callbacks);
					ImGui::EndTabItem();
				};

				ImGui::EndTabBar();
			};
		};

		ImGui::End();

		DrawDialogs(callbacks);
	};

	void PluginsPanel::DrawStatus()
	{
		if (m_running)
		{
			const std::string last = LastLine();

			ImGui::TextUnformatted(m_running->title.c_str());

			if (!last.empty())
			{
				ImGui::SameLine();
				ImGui::TextDisabled("%s", last.c_str());
			};
		}
		else if (!m_failure.empty())
			ImGui::TextColored(EditorTheme::ErrorText, "%s", m_failure.c_str());
	};

	void PluginsPanel::DrawInstalled(const Callbacks& callbacks)
	{
		constexpr ImGuiTableFlags table_flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV;

		const bool busy = IsBusy();
		const bool has_project = !callbacks.projectFile().empty();

		ImGui::BeginDisabled(busy);

		if (ImGui::Button("Add"))
			ImGui::OpenPopup(add_popup);

		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(!AnyUpdate());

		if (ImGui::Button("Update All"))
			UpdateAll(callbacks);

		ImGui::EndDisabled();

		if (ImGui::BeginPopup(add_popup))
		{
			if (ImGui::MenuItem("Library..."))
				m_library->Open();

			if (ImGui::MenuItem("Source Folder...", nullptr, false, can_build))
				m_sourceFolder->Open();

			ImGui::EndPopup();
		};

		if (!ImGui::BeginTable("##installed", installed_columns, table_flags))
			return;

		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Update###update_column", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("Project", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableHeadersRow();

		for (size_t i = 0; i < m_installed.size(); ++i)
		{
			const Plugins::Plugin& plugin = m_installed[i];
			const bool removable = plugin.user || !plugin.source.empty() || !plugin.manifest.empty();

			ImGui::PushID((int)i);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(plugin.name.c_str());
			ImGui::SetItemTooltip("%s", plugin.library.string().c_str());
			ImGui::TableNextColumn();
			DrawUpdate(plugin, callbacks);
			ImGui::TableNextColumn();

			const bool everywhere = plugin.user && plugin.source.empty();
			bool in_project = plugin.project || everywhere;

			ImGui::BeginDisabled(busy || !has_project || everywhere);

			if (ImGui::Checkbox("##project", &in_project))
				SetInProject(plugin, in_project, callbacks);

			ImGui::EndDisabled();

			if (everywhere && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_ForTooltip))
				ImGui::SetTooltip("Loads in every project");

			ImGui::TableNextColumn();
			ImGui::BeginDisabled(busy || !removable);

			if (ImGui::Button("Remove"))
			{
				m_removing = plugin;
				m_askRemove = true;
			};

			ImGui::EndDisabled();
			ImGui::PopID();
		};

		ImGui::EndTable();
	};

	void PluginsPanel::DrawBrowse(const Callbacks& callbacks)
	{
		const bool busy = IsBusy();
		const bool has_project = !callbacks.projectFile().empty();
		const float download_width = ButtonWidth("Download");
		const ImGuiStyle& style = ImGui::GetStyle();

		if (ImGui::BeginTable("##catalogue", browse_columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
		{
			ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("##download", ImGuiTableColumnFlags_WidthFixed, download_width);

			for (size_t i = 0; i < m_catalogue.size(); ++i)
			{
				const Plugins::Listing& listing = m_catalogue[i];

				ImGui::PushID((int)i);
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(listing.name.c_str());
				ImGui::PushTextWrapPos(0.0f);
				ImGui::TextDisabled("%s", listing.description.c_str());
				ImGui::PopTextWrapPos();
				ImGui::TableNextColumn();

				const Plugins::Plugin* const downloaded = Downloaded(listing.name);
				const bool installed = downloaded && (downloaded->project || !has_project);

				ImGui::BeginDisabled(installed || busy);

				if (ImGui::Button(installed ? "Installed" : "Download", ImVec2(download_width, 0.0f)))
					Download(listing.repository, listing.name, callbacks);

				ImGui::EndDisabled();
				ImGui::PopID();
			};

			ImGui::EndTable();
		};

		ImGui::Separator();
		ImGui::SetNextItemWidth(-(download_width + style.ItemSpacing.x));
		ImGui::InputTextWithHint("##repository", "Repository URL", m_repository, sizeof(m_repository));
		ImGui::SameLine();

		const std::string name = Plugins::NameOf(m_repository);

		ImGui::BeginDisabled(busy || !Plugins::IsRepository(m_repository) || !Plugins::IsFolderName(name));

		if (ImGui::Button("Download##repository", ImVec2(download_width, 0.0f)))
			Download(m_repository, name, callbacks);

		ImGui::EndDisabled();
	};

	void PluginsPanel::DrawDialogs(const Callbacks& callbacks)
	{
		m_library->Display();

		if (m_library->HasSelected())
		{
			AddLibrary(m_library->GetSelected(), callbacks);
			m_library->ClearSelected();
		};

		m_sourceFolder->Display();

		if (m_sourceFolder->HasSelected())
		{
			Build(m_sourceFolder->GetSelected(), callbacks);
			m_sourceFolder->ClearSelected();
		};

		if (m_askRemove)
		{
			ImGui::OpenPopup(remove_popup);
			m_askRemove = false;
		};

		if (ImGui::BeginPopupModal(remove_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::Text("Remove %s?", m_removing ? m_removing->name.c_str() : "");

			if (ImGui::Button("Remove") && m_removing)
			{
				Remove(*m_removing, callbacks);
				m_removing.reset();
				ImGui::CloseCurrentPopup();
			};

			ImGui::SameLine();

			if (ImGui::Button("Cancel"))
			{
				m_removing.reset();
				ImGui::CloseCurrentPopup();
			};

			ImGui::EndPopup();
		};
	};

	#pragma endregion

	#pragma region Actions

	void PluginsPanel::Rescan(const Callbacks& callbacks)
	{
		m_installed = Plugins::Installed(callbacks.userFolder(), ProjectExtensions(callbacks));
		m_catalogue = Plugins::Catalogue(Plugins::CatalogueFile(callbacks.engineRoot()));
		m_stale = false;
		m_updates.Check(m_installed);
	};

	std::vector<std::string> PluginsPanel::ProjectExtensions(const Callbacks& callbacks) const
	{
		const std::filesystem::path project_file = callbacks.projectFile();

		if (project_file.empty())
			return { };

		return Plugins::ProjectExtensions(ReadText(project_file), project_file.parent_path());
	};

	void PluginsPanel::Fail(const std::string& message)
	{
		m_failure = message;
		std::cerr << "Plugins: " << message << std::endl;
	};

	const Plugins::Plugin* PluginsPanel::Downloaded(const std::string& name) const
	{
		const auto found = std::ranges::find_if(m_installed, [&name](const Plugins::Plugin& plugin)
		{
			return !plugin.source.empty()
				&& SameName(plugin.source.filename().string(), name);
		});

		return found == m_installed.end() ? nullptr : &*found;
	};

	void PluginsPanel::AddLibrary(const std::filesystem::path& library, const Callbacks& callbacks)
	{
		std::string error;
		const std::filesystem::path copy = Plugins::AddLibrary(library, callbacks.userFolder(), &error);

		if (copy.empty())
		{
			Fail(error);
			return;
		};

		m_failure.clear();
		m_stale = true;

		m_queued.push_back([copy](const Callbacks& applied)
		{
			applied.close(copy);
			applied.open(copy);
		});
	};

	void PluginsPanel::Build(const std::filesystem::path& source, const Callbacks& callbacks)
	{
		std::error_code code;

		if (!std::filesystem::exists(source / Plugins::build_script, code))
		{
			Fail(source.filename().string() + " has no " + Plugins::build_script);
			return;
		};

		const std::string command = Plugins::BuildCommand(source, callbacks.engineRoot(), callbacks.userFolder());

		Enqueue({
			"Building " + source.filename().string(),
			[command](const Report& report, const std::atomic<bool>& abort) { return HiddenProcess::Run(command, report, &abort); },
			[this, source](bool succeeded, const Callbacks& finished)
			{
				if (succeeded)
					Reload(source, finished);
			} });
	};

	void PluginsPanel::Download(const std::string& repository, const std::string& name, const Callbacks& callbacks)
	{
		if (!Plugins::IsRepository(repository) || !Plugins::IsFolderName(name))
		{
			Fail("Not a repository: " + repository);
			return;
		};

		const std::filesystem::path destination = Plugins::SourceFolder(callbacks.userFolder(), name);

		if (const Plugins::Plugin* const downloaded = Downloaded(name))
		{
			if (!downloaded->project && !callbacks.projectFile().empty())
				SetInProject(*downloaded, true, callbacks);

			return;
		};

		const std::string download = Plugins::DownloadCommand(repository, destination);
		const std::string build = Plugins::BuildCommand(destination, callbacks.engineRoot(), callbacks.userFolder());

		const std::filesystem::path project_file = callbacks.projectFile();

		const std::string install = project_file.empty()
			? std::string()
			: Plugins::InstallCommand(destination, project_file.parent_path(), false);

		Enqueue({
			"Downloading " + name,
			[destination, download, build, install](const Report& report, const std::atomic<bool>& abort)
			{
				std::error_code code;

				if (!std::filesystem::exists(destination, code) && !HiddenProcess::Run(download, report, &abort))
					return false;

				if (build.empty())
				{
					report("Building plugins needs Windows");
					return false;
				};

				if (!HiddenProcess::Run(build, report, &abort))
					return false;

				return install.empty() || HiddenProcess::Run(install, report, &abort);
			},
			[this, destination, install](bool succeeded, const Callbacks& finished)
			{
				if (!succeeded)
					return;

				Reload(destination, finished);

				if (install.empty())
					return;

				for (const Plugins::Plugin& plugin : m_installed)
					if (SameFolder(plugin.source, destination))
						EditProject(plugin, true, finished);

				finished.compileScripts();
				m_stale = true;
			} });
	};

	void PluginsPanel::Remove(const Plugins::Plugin& plugin, const Callbacks& callbacks)
	{
		const std::filesystem::path user_folder = callbacks.userFolder();
		const std::filesystem::path project_file = callbacks.projectFile();

		const std::string uninstall = plugin.project && !plugin.source.empty() && !project_file.empty()
			? Plugins::InstallCommand(plugin.source, project_file.parent_path(), true)
			: std::string();

		Enqueue({
			"Removing " + plugin.name,
			[uninstall](const Report& report, const std::atomic<bool>& abort) { return uninstall.empty() || HiddenProcess::Run(uninstall, report, &abort); },
			[this, plugin, user_folder, uninstall](bool succeeded, const Callbacks& finished)
			{
				if (!succeeded)
					return;

				if (plugin.user)
					finished.close(plugin.library);

				if (plugin.project)
					EditProject(plugin, false, finished);

				if (!uninstall.empty())
					finished.compileScripts();

				Enqueue({
					"Deleting " + plugin.name,
					[plugin, user_folder](const Report& report, const std::atomic<bool>&)
					{
						std::string error;

						if (Plugins::Remove(plugin, user_folder, &error))
							return true;

						report(error);
						return false;
					},
					[this](bool, const Callbacks&) { m_stale = true; } });
			} });
	};

	void PluginsPanel::SetInProject(const Plugins::Plugin& plugin, bool enable, const Callbacks& callbacks)
	{
		const std::string install = plugin.source.empty()
			? std::string()
			: Plugins::InstallCommand(plugin.source, callbacks.projectFile().parent_path(), !enable);

		Enqueue({
			"Project: " + plugin.name,
			[install](const Report& report, const std::atomic<bool>& abort) { return install.empty() || HiddenProcess::Run(install, report, &abort); },
			[this, plugin, enable, install](bool succeeded, const Callbacks& finished)
			{
				if (succeeded)
					EditProject(plugin, enable, finished);

				if (succeeded && !install.empty())
					finished.compileScripts();

				m_stale = true;
			} });
	};

	void PluginsPanel::EditProject(const Plugins::Plugin& plugin, bool enable, const Callbacks& callbacks)
	{
		const std::filesystem::path project_file = callbacks.projectFile();

		if (project_file.empty())
			return;

		const std::filesystem::path folder = project_file.parent_path();
		const std::string text = ReadText(project_file);

		const std::string edited = enable
			? Plugins::WithExtension(text, plugin.library, folder)
			: Plugins::WithoutExtension(text, plugin.library, folder);

		if (edited != text && !WriteText(project_file, edited))
		{
			Fail("Could not write " + project_file.string());
			return;
		};

		callbacks.setProjectExtensions(Plugins::ProjectExtensions(edited, folder));
	};

	void PluginsPanel::Reload(const std::filesystem::path& source, const Callbacks& callbacks)
	{
		Rescan(callbacks);

		for (const Plugins::Plugin& plugin : m_installed)
		{
			if (!plugin.user || !SameFolder(plugin.source, source))
				continue;

			callbacks.close(plugin.library);
			callbacks.open(plugin.library);
		};
	};

	#pragma endregion

	#pragma region Jobs

	void PluginsPanel::Enqueue(Job job)
	{
		m_jobs.push_back(std::move(job));
	};

	void PluginsPanel::Start(Job job)
	{
		{
			const std::lock_guard<std::mutex> lock(m_mutex);
			m_lines.clear();
		};

		m_failure.clear();
		m_finished = false;
		m_succeeded = false;
		m_running = std::move(job);

		m_thread = std::thread([this, work = m_running->work]
		{
			const Report report = [this](const std::string& line)
			{
				const std::lock_guard<std::mutex> lock(m_mutex);

				m_lines.push_back(line);

				if (m_lines.size() > kept_lines)
					m_lines.erase(m_lines.begin());
			};

			try
			{
				m_succeeded = work(report, m_abort);
			}
			catch (const std::exception& error)
			{
				report(error.what());
			};

			m_finished = true;
		});
	};

	void PluginsPanel::Finish(const Callbacks& callbacks)
	{
		m_thread.join();

		Job job = std::move(*m_running);
		const bool succeeded = m_succeeded;

		m_running.reset();

		if (!succeeded)
		{
			std::vector<std::string> lines;

			{
				const std::lock_guard<std::mutex> lock(m_mutex);
				lines = m_lines;
			};

			const size_t first = lines.size() > failure_lines ? lines.size() - failure_lines : 0;

			for (size_t i = first; i < lines.size(); ++i)
				std::cerr << lines[i] << std::endl;

			Fail(job.title + " failed");
		};

		if (job.done)
			job.done(succeeded, callbacks);
	};

	void PluginsPanel::ApplyQueued(const Callbacks& callbacks)
	{
		m_updates.Collect();

		if (m_running && m_finished)
			Finish(callbacks);

		if (!m_running && !m_jobs.empty())
		{
			Job next = std::move(m_jobs.front());

			m_jobs.pop_front();
			Start(std::move(next));
		};

		std::vector<Operation> queued = std::move(m_queued);

		m_queued.clear();

		for (const Operation& operation : queued)
			operation(callbacks);
	};

	#pragma endregion
};

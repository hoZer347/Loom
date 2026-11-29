#include "PluginUpdates.h"

#include "Executable.h"
#include "HiddenProcess.h"

#include <algorithm>
#include <charconv>
#include <utility>


namespace Loom
{
	namespace
	{
		// The last line a command wrote, empty when it failed or wrote none.
		std::string Answer(const std::string& command, const std::atomic<bool>& abort)
		{
			std::string last;

			const bool succeeded = HiddenProcess::Run(
				command,
				[&last](const std::string& line)
				{
					if (!line.empty())
						last = line;
				},
				&abort);

			return succeeded ? last : std::string();
		};

		std::optional<long long> Number(const std::string& text)
		{
			long long value = 0;
			const auto [end, code] = std::from_chars(text.data(), text.data() + text.size(), value);

			if (text.empty() || code != std::errc() || end != text.data() + text.size())
				return std::nullopt;

			return value;
		};
	};

	PluginUpdates::PluginUpdates()
		: m_thread([this] { Run(); })
	{
	};

	PluginUpdates::~PluginUpdates()
	{
		{
			const std::lock_guard<std::mutex> lock(m_mutex);
			m_stopping = true;
			m_abort = true;
		};

		m_wake.notify_one();
		m_thread.join();
	};

	#pragma region Main thread

	std::string PluginUpdates::KeyOf(const Plugins::Plugin& plugin)
	{
		return plugin.library.lexically_normal().generic_string();
	};

	void PluginUpdates::Check(const std::vector<Plugins::Plugin>& plugins)
	{
		{
			const std::lock_guard<std::mutex> lock(m_mutex);

			if (!m_request)
				m_request = Request{ };

			for (const Plugins::Plugin& plugin : plugins)
			{
				const std::string key = KeyOf(plugin);

				const bool pending = std::ranges::any_of(m_request->plugins, [&key](const Plugins::Plugin& other)
				{
					return KeyOf(other) == key;
				});

				if (!pending)
					m_request->plugins.push_back(plugin);
			};
		};

		m_wake.notify_one();
	};

	bool PluginUpdates::Collect()
	{
		std::map<std::string, Plugins::Freshness> arrived;

		{
			const std::lock_guard<std::mutex> lock(m_mutex);
			arrived.swap(m_arrived);
		};

		for (auto& [key, freshness] : arrived)
			m_known[key] = std::move(freshness);

		return !arrived.empty();
	};

	std::optional<Plugins::Freshness> PluginUpdates::Find(const Plugins::Plugin& plugin) const
	{
		const auto found = m_known.find(KeyOf(plugin));

		if (found == m_known.end())
			return std::nullopt;

		return found->second;
	};

	#pragma endregion

	#pragma region Worker

	void PluginUpdates::Run()
	{
		std::unique_lock<std::mutex> lock(m_mutex);

		while (true)
		{
			m_wake.wait(lock, [this] { return m_stopping || m_request.has_value(); });

			if (m_stopping)
				return;

			const Request request = std::move(*m_request);

			m_request.reset();
			lock.unlock();

			std::map<std::string, Plugins::Freshness> measured;

			for (const Plugins::Plugin& plugin : request.plugins)
				measured[KeyOf(plugin)] = Measure(plugin);

			lock.lock();

			for (auto& [key, freshness] : measured)
				m_arrived[key] = std::move(freshness);
		};
	};

	Plugins::Freshness PluginUpdates::Measure(const Plugins::Plugin& plugin)
	{
		Plugins::Freshness freshness;

		freshness.library = Plugins::WriteTime(plugin.library);
		freshness.editor = Plugins::WriteTime(ExecutablePath()).value_or(std::chrono::sys_seconds{ });

		const std::string last_commit = plugin.source.empty() ? std::string() : Plugins::LastCommitCommand(plugin.source);

		if (last_commit.empty())
			return freshness;

		const std::optional<long long> seconds = Number(Answer(last_commit, m_abort));

		if (!seconds)
			return freshness;

		freshness.commit = std::chrono::sys_seconds{ std::chrono::seconds{ *seconds } };

		HiddenProcess::Run(Plugins::FetchCommand(plugin.source), [](const std::string&) { }, &m_abort);

		const std::optional<long long> behind = Number(Answer(Plugins::BehindCommand(plugin.source), m_abort));

		freshness.behind = behind ? (int)*behind : 0;

		return freshness;
	};

	#pragma endregion
};

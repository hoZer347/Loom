#include "HiddenProcess.h"

#include <array>
#include <chrono>
#include <thread>

// The editor runs on Windows and Linux, but the web test build compiles this too.
#ifdef _WIN32

#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>


namespace Loom
{
	namespace
	{
		constexpr DWORD read_size = 4096;
	};

	bool HiddenProcess::Start(std::string command_line, void* job)
	{
		SECURITY_ATTRIBUTES inherit{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
		HANDLE read = nullptr;
		HANDLE write = nullptr;

		if (!CreatePipe(&read, &write, &inherit, 0))
			return false;

		SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);

		SIZE_T attributes_size = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &attributes_size);

		std::vector<char> attributes(attributes_size);

		STARTUPINFOEXA startup{ };
		startup.StartupInfo.cb = sizeof(STARTUPINFOEXA);
		startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		startup.StartupInfo.hStdOutput = write;
		startup.StartupInfo.hStdError = write;
		startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());

		InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributes_size);
		UpdateProcThreadAttribute(
			startup.lpAttributeList,
			0,
			PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
			&write,
			sizeof(write),
			nullptr,
			nullptr);

		// Without a job from the caller, one of its own lets Stop reach what the process starts.
		void* own_job = job == nullptr ? CreateJobObjectA(nullptr, nullptr) : nullptr;
		void* const assigned = job != nullptr ? job : own_job;

		PROCESS_INFORMATION started{ };

		const bool ok = CreateProcessA(
			nullptr,
			command_line.data(),
			nullptr,
			nullptr,
			TRUE,
			(assigned != nullptr ? CREATE_SUSPENDED : 0) | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
			nullptr,
			nullptr,
			&startup.StartupInfo,
			&started);

		DeleteProcThreadAttributeList(startup.lpAttributeList);

		// With this handle gone, the pipe ends once the child and its children exit.
		CloseHandle(write);

		if (!ok)
		{
			CloseHandle(read);

			if (own_job != nullptr)
				CloseHandle(own_job);

			return false;
		};

		// Suspended until it is in the job, so nothing it starts can get out first.
		if (assigned != nullptr)
		{
			const bool in_job = AssignProcessToJobObject(assigned, started.hProcess) != FALSE;

			ResumeThread(started.hThread);

			if (own_job != nullptr && in_job)
				m_job = own_job;
			else if (own_job != nullptr)
				CloseHandle(own_job);
		};

		CloseHandle(started.hThread);

		m_process = started.hProcess;
		m_output = read;

		return true;
	};

	void HiddenProcess::ReadLines(const std::function<void(const std::string&)>& on_line)
	{
		std::array<char, read_size> buffer{ };
		std::string line;
		DWORD count = 0;

		while (ReadFile(m_output, buffer.data(), read_size, &count, nullptr) && count > 0)
			for (DWORD i = 0; i < count; i++)
			{
				const char c = buffer[i];

				if (c == '\r')
					continue;

				if (c != '\n')
				{
					line += c;
					continue;
				};

				on_line(line);
				line.clear();
			};

		if (!line.empty())
			on_line(line);

		CloseHandle(m_output);
		m_output = nullptr;
	};

	void HiddenProcess::Stop()
	{
		constexpr UINT killed = 1;

		if (m_job != nullptr)
			TerminateJobObject(m_job, killed);
		else if (m_process != nullptr)
			TerminateProcess(m_process, killed);
	};

	unsigned long HiddenProcess::Finish()
	{
		DWORD exit_code = 1;

		WaitForSingleObject(m_process, INFINITE);
		GetExitCodeProcess(m_process, &exit_code);
		CloseHandle(m_process);

		if (m_job != nullptr)
			CloseHandle(m_job);

		m_job = nullptr;
		m_process = nullptr;

		return exit_code;
	};
};

#elif !defined(__EMSCRIPTEN__)

#include <cstdint>

#include <csignal>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>


namespace Loom
{
	namespace
	{
		constexpr size_t read_size = 4096;
		constexpr int exec_failed = 127;

		void* FromInt(intptr_t value)
		{
			return reinterpret_cast<void*>(value);
		};

		intptr_t ToInt(void* value)
		{
			return reinterpret_cast<intptr_t>(value);
		};
	};

	// The child leads a process group of its own, so the job's owner can stop everything it started at once.
	bool HiddenProcess::Start(std::string command_line, void*)
	{
		int pipe_ends[2];

		if (pipe2(pipe_ends, O_CLOEXEC) != 0)
			return false;

		const pid_t child = fork();

		if (child < 0)
		{
			close(pipe_ends[0]);
			close(pipe_ends[1]);
			return false;
		};

		if (child == 0)
		{
			setpgid(0, 0);
			dup2(pipe_ends[1], STDOUT_FILENO);
			dup2(pipe_ends[1], STDERR_FILENO);
			execl("/bin/sh", "sh", "-c", command_line.c_str(), nullptr);
			_exit(exec_failed);
		};

		close(pipe_ends[1]);

		setpgid(child, child);

		m_process = FromInt(child);
		m_output = FromInt(pipe_ends[0]);

		return true;
	};

	void HiddenProcess::ReadLines(const std::function<void(const std::string&)>& on_line)
	{
		std::array<char, read_size> buffer{ };
		std::string line;
		ssize_t count = 0;
		const int fd = static_cast<int>(ToInt(m_output));

		while ((count = read(fd, buffer.data(), read_size)) > 0)
			for (ssize_t i = 0; i < count; i++)
			{
				const char c = buffer[i];

				if (c == '\r')
					continue;

				if (c != '\n')
				{
					line += c;
					continue;
				};

				on_line(line);
				line.clear();
			};

		if (!line.empty())
			on_line(line);

		close(fd);
		m_output = nullptr;
	};

	void HiddenProcess::Stop()
	{
		if (m_process != nullptr)
			kill(-static_cast<pid_t>(ToInt(m_process)), SIGKILL);
	};

	unsigned long HiddenProcess::Finish()
	{
		int status = 0;

		waitpid(static_cast<pid_t>(ToInt(m_process)), &status, 0);
		m_process = nullptr;

		return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
	};
};

#endif

#ifndef __EMSCRIPTEN__

namespace Loom
{
	bool HiddenProcess::Run(
		const std::string& command_line,
		const std::function<void(const std::string&)>& on_line,
		const std::atomic<bool>* stop)
	{
		constexpr std::chrono::milliseconds poll{ 20 };

		HiddenProcess hidden;

		if (!hidden.Start(command_line))
			return false;

		std::atomic<bool> reading{ true };
		std::thread watcher;

		if (stop != nullptr)
			watcher = std::thread([&hidden, &reading, stop, poll]
			{
				while (reading)
				{
					if (*stop)
					{
						hidden.Stop();
						return;
					};

					std::this_thread::sleep_for(poll);
				};
			});

		hidden.ReadLines(on_line);
		reading = false;

		if (watcher.joinable())
			watcher.join();

		return hidden.Finish() == 0 && (stop == nullptr || !*stop);
	};
};

#endif

#pragma once

#include <string>

namespace pcremote
{
	enum class ServerOutputType
	{
		Executable = 0,
		DynamicLibrary = 1,
		ShellcodeBinary = 2
	};

	bool BuildConfiguredServer(const std::wstring& templateDirectory,
		const std::wstring& outputDirectory,
		const std::wstring& host,
		unsigned short port,
		ServerOutputType outputType,
		std::wstring& outputArtifact,
		std::wstring& errorText);
}

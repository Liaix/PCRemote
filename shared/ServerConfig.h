#pragma once

#include <cstddef>
#include <cstdint>

namespace pcremote_config
{
	constexpr std::uint32_t kMagic = 0x47464350; // "PCFG"
	constexpr std::uint16_t kVersion = 1;
	constexpr size_t kHostCapacity = 256;

#pragma pack(push, 1)
	struct EmbeddedServerConfig
	{
		std::uint32_t magic;
		std::uint16_t version;
		std::uint16_t port;
		char host[kHostCapacity];
		std::uint32_t checksum;
	};
#pragma pack(pop)

	inline std::uint32_t CalculateChecksum(
		const EmbeddedServerConfig& config)
	{
		const unsigned char* bytes =
			reinterpret_cast<const unsigned char*>(&config);
		const size_t length = offsetof(EmbeddedServerConfig, checksum);
		std::uint32_t hash = 2166136261u;
		for (size_t index = 0; index < length; ++index)
		{
			hash ^= bytes[index];
			hash *= 16777619u;
		}
		return hash;
	}

	inline bool IsValid(const EmbeddedServerConfig& config)
	{
		return config.magic == kMagic &&
			config.version == kVersion &&
			config.port != 0 &&
			config.host[0] != '\0' &&
			config.host[kHostCapacity - 1] == '\0' &&
			config.checksum == CalculateChecksum(config);
	}
}

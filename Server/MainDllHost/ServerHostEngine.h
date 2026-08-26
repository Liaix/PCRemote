#pragma once

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

int RunServer(int argc, wchar_t* argv[], HANDLE stopEvent,
	HMODULE configModule);

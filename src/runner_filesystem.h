#pragma once
#include <filesystem>
#include <initializer_list>

void restrict_runner_filesystem(std::initializer_list<std::filesystem::path> writable_roots);

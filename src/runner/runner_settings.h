#pragma once

#include "settings_store.h"

struct Session;
class Frontend;

void apply_profile_settings(Frontend& ui, const RunnerOptions& options);
void apply_session_settings(Session& session, RunnerOptions& options, const std::filesystem::path& game_config_dir,
                            const std::string& input_system, const char* library_name);
SettingsSnapshot settings_snapshot(const Session& session);
RunnerOptions restart_options(const Session& session, const RunnerOptions& options);

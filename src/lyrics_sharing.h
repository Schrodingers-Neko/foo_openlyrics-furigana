#pragma once
#include <string>

namespace lyrics_sharing
{
    struct Settings
    {
        bool enabled = false;
        int port = 27636;
        std::string origins, token;
    };
    struct Status
    {
        std::string state = "Disabled", error;
        size_t clients = 0;
    };
    Settings settings(); // Main thread; persistent preferences.
    void save_settings(const Settings& settings);
    std::string new_token();
    void apply_preferences();
    Status status();
    void initialize();
    void shutdown();
}

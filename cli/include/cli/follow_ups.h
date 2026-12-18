// FTracker/cli/include/cli/follow_ups.h
// "What would you probably do next?" The menu shows these as lettered shortcuts.
#pragma once

#include <cli/commands.h>

#include <string>
#include <vector>

namespace cli {
    struct FollowUp {
        std::string label;
        Args command;          // a normal command, run through the usual router
        bool asksDay = false;  // ask for a date first and add it to the command
    };

    // Suggestions after `words` ran successfully. ctx.focus says what that command touched.
    std::vector<FollowUp> followUps(Context &ctx, const Args &words);
} // namespace cli

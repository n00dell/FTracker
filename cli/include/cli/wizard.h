// FTracker/cli/include/cli/wizard.h
// Shared pieces of the two-stage "add" wizards: basics first, optional extras second, then "Add another?".
#pragma once

#include <cli/console.h>

#include <pesa/pesa.h>

#include <string>
#include <string_view>

namespace cli {
    struct Price {
        pesa::Money amount = 0;
        bool estimate = false;
    };

    // "20000", "~20000" or "estimate 20000". Throws a friendly Error for anything else, or for 0.
    Price parsePrice(std::string_view text);

    // Stage 2. Enter saves (false), y asks the optional questions (true), q cancels, < goes back.
    bool askExtras(Console &io, const std::string &summary);

    // After saving. Only "y" repeats. It never throws: the item is already saved.
    bool askAnother(Console &io);

    // Runs add(first) again and again while the person says yes. add() asks its questions and saves one thing.
    // Once something is saved, leaving a later round is a normal finish, not a cancelled command.
    template<typename Add>
    void repeatAdding(Console &io, Add add) {
        bool first = true;
        while (true) {
            try {
                add(first);
                first = false;
            } catch (const Cancelled &) {
                if (first) throw;
                return;
            } catch (const GoBack &) {
                if (first) throw;
                return;
            } catch (const pesa::Error &e) {
                if (first) throw;
                io.out() << "  " << e.what() << "\n"; // e.g. a name already used: try that one again
                continue;
            }
            if (!askAnother(io)) return;
        }
    }
} // namespace cli

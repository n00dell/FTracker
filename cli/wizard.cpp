//
// Created by lee on 12/18/26.
//
// FTracker/cli/wizard.cpp
#include <cli/wizard.h>

#include <cli/text.h>

namespace cli {
    Price parsePrice(std::string_view text) {
        std::string value = toLower(std::string(text));
        Price price;
        if (value.starts_with("~")) {
            price.estimate = true;
            value.erase(0, 1);
        } else if (value.starts_with("estimate ")) {
            price.estimate = true;
            value.erase(0, 9);
        }
        const auto start = value.find_first_not_of(' ');
        value.erase(0, start == std::string::npos ? value.size() : start);
        price.amount = parseAmount(value);
        if (price.amount <= 0) throw pesa::Error("The amount must be more than 0.");
        return price;
    }

    bool askExtras(Console &io, const std::string &summary) {
        while (true) {
            const auto line = io.readLine("Configure extras? [" + summary + "] (y / Enter to save): ");
            if (!line) throw Cancelled{};
            const std::string answer = toLower(*line);
            if (answer == "q") throw Cancelled{};
            if (answer == "<") throw GoBack{};
            if (answer.empty() || answer == "n" || answer == "no") return false;
            if (answer == "y" || answer == "yes") return true;
            io.out() << "  Type y for extras, or press Enter to save.\n";
        }
    }

    bool askAnother(Console &io) {
        const auto line = io.readLine("Add another? [y/N]: ");
        if (!line) {
            io.out() << "\n";
            return false;
        }
        const std::string answer = toLower(*line);
        return answer == "y" || answer == "yes";
    }
} // namespace cli

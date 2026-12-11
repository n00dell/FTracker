// FTracker/core/include/pesa/categories.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {
    inline constexpr int kDefaultApproachingPercent = 80;

    struct Category {
        CategoryId id = 0;
        std::string name;
        int sortOrder = 0;
        bool isActive = true; // false = paused (name stays reserved)
        bool isDeleted = false; // true  = soft deleted (name is free to reuse)
        bool isSystem = false; // true  = built in (Misc): cannot be renamed, paused or deleted
        std::optional<Date> expiresOn;      // the LAST day it is in use; it pauses itself after that
        std::optional<Money> budgetAmount;  // KES per pay period; empty = no budget
        int approachingPercent = kDefaultApproachingPercent; // only meaningful when there is a budget
    };

    // Where a budgeted category stands. Never blocks anything: it is information only.
    enum class BudgetState { OnTrack, Approaching, Exceeded };

    // The one place the rule lives (whole-number maths, so no rounding surprises):
    //   spent > budget                      -> Exceeded
    //   spent >= budget * percent / 100     -> Approaching   (this includes spent == budget)
    //   otherwise                           -> OnTrack
    [[nodiscard]] BudgetState budgetState(Money spent, Money budget, int approachingPercent);

    struct BudgetStatus {
        Category category;
        Money budget = 0;
        Money spent = 0;
        int approachingPercent = kDefaultApproachingPercent;
        BudgetState state = BudgetState::OnTrack;

        [[nodiscard]] Money over() const { return spent > budget ? spent - budget : 0; }
        [[nodiscard]] Money left() const { return spent < budget ? budget - spent : 0; }
    };

    // Created and owned by Pesa. Use it through app.categories().
    class Categories {
    public:
        explicit Categories(detail::Database &db) noexcept : db_(db) {
        }

        CategoryId add(std::string_view name);

        void rename(CategoryId id, std::string_view newName);

        void setActive(CategoryId id, bool active);

        void remove(CategoryId id); // soft delete: hides it, keeps the row
        void restore(CategoryId id); // undo a delete (fails if the name is taken again)
        // A short-lived category: it pauses itself after this day (Misc cannot have one). Empty removes it.
        // Resuming a paused category (setActive) also removes its end date.
        void setExpiry(CategoryId id, std::optional<Date> lastDay);
        // On launch: pauses categories whose last day has passed. Returns their names.
        std::vector<std::string> pauseExpired(const Date& today);

        // ---- budgets ----
        // Sets the budget for each pay period. `approachingPercent` empty = keep what the category has
        // (80 for a category that never had one).
        void setBudget(CategoryId id, Money amount, std::optional<int> approachingPercent = std::nullopt);
        // Changes only the threshold. Refused when the category has no budget yet.
        void setApproachingPercent(CategoryId id, int approachingPercent);
        // Removes the budget and puts the threshold back to 80.
        void clearBudget(CategoryId id);
        // Every non-deleted category that has a budget, with what it has spent in the open period
        // (up to `today`). Empty when there is no open period.
        [[nodiscard]] std::vector<BudgetStatus> budgetStatuses(const Date& today) const;

        // The built-in "Misc" category: home for anything that fits nowhere else.
        [[nodiscard]] CategoryId misc() const;

        // Finds a row even if it is deleted, so history can still look it up.
        [[nodiscard]] std::optional<Category> find(CategoryId id) const;

        [[nodiscard]] std::vector<Category> list(Visibility show = Visibility::ActiveOnly) const;

    private:
        detail::Database &db_;
    };
} // namespace pesa
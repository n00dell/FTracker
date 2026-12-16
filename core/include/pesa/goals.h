// FTracker/core/include/pesa/goals.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/entries.h>    // FundedFrom
#include <pesa/savings.h>
#include <pesa/settings.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {

    // How a purchase is paid. The numbers are stored in the file, so never renumber them.
    enum class BuyMethod : int {
        FromSavings  = 0,   // update savings: the price comes out of a pot (Main savings unless you pick)
        MoveToEarned = 1,   // move the price from savings into earned, then it is spent from earned
        FromEarned   = 2,   // spend it from earned
    };

    struct Goal {
        GoalId                 id = 0;
        std::string            name;
        Money                  amount = 0;
        int                    priority = 0;                 // lower comes first: 1 beats 100
        std::optional<Date>    dueDate;
        FundedFrom             fundedFrom = FundedFrom::Earned;
        bool                   donated = false;              // a gift: buying it deducts nothing
        bool                   autoBuy = false;              // buys itself on its date (needs a date)
        std::optional<Date>    boughtOn;                     // empty = still to buy
        std::optional<BuyMethod> boughtHow;                  // empty for a gift
        bool                   isEstimate = false;           // the amount is a guess
        std::optional<Money>   paidAmount;                   // the real price, once bought
        std::optional<PotId>   potId;                        // the savings pot it is saved in (empty = a general goal)
        std::optional<Date>    expiryDate;                   // the deadline: after it the goal is missed


        [[nodiscard]] bool isBought() const { return boughtOn.has_value(); }
    };

    struct NewGoal {
        std::string         name;
        Money               amount = 0;
        int                 priority = 0;
        std::optional<Date> dueDate;
        FundedFrom          fundedFrom = FundedFrom::Earned;
        bool                donated = false;
        bool                autoBuy = false;
        bool                isEstimate = false;
        std::optional<PotId> potId; // a goal in a pot is always paid from savings
        std::optional<Date>  expiryDate;
    };

    // Only the fields that are set change. To remove the date, set `clearDate`.
    struct GoalEdit {
        std::optional<std::string> name;
        std::optional<Money>       amount;
        std::optional<int>         priority;
        std::optional<Date>        dueDate;
        bool                       clearDate = false;
        std::optional<FundedFrom>  fundedFrom;
        std::optional<bool>        donated;
        std::optional<bool>        autoBuy;
        std::optional<bool>        isEstimate;
        std::optional<PotId>       potId;
        bool                       clearPot = false;
        std::optional<Date>        expiryDate;
        bool                       clearExpiry = false;
    };

    // How an open goal stands against the money it is funded from. Goals are counted in
    // priority order, so `shortBy` is how much MORE you would need to afford this goal
    // AND every goal above it that is paid from the same place.
    struct GoalStatus {
        Goal  goal;
        bool  covered = false;
        Money shortBy = 0;
        std::string potName;   // the pot the goal lives in ("" for a general goal)
    };

    // ---- waterfall ----
    // A pot's balance is shared out over the open goals that live in it, in this order: priority (lower first), then
    // expiry date (sooner first, goals with no expiry last), then id. Nothing is stored: it is worked out every time
    // from the pot's balance, so a pot is never split or counted twice.
    struct WaterfallEntry {
        Goal  goal;
        Money allocated = 0;
        Money shortBy = 0;      // goal.amount - allocated
        bool  covered = false;
    };

    // Badge of a pot, from its earliest expiring open goal.
    enum class Urgency { None, Watch, Soon, Overdue };
    inline constexpr int kSoonDays = 14;   // expiry within 14 days: "Soon"
    inline constexpr int kWatchDays = 45;  // within 45 days: "Watch"

    struct PotWaterfall {
        Pot                       pot;
        std::vector<WaterfallEntry> goals;     // in waterfall order
        Money                     unallocated = 0; // balance left once every goal is covered
        std::optional<Date>       earliestExpiry;
        Urgency                   urgency = Urgency::None;
        std::vector<std::string>  warnings;    // non-blocking: nothing is ever stopped by them
    };

    [[nodiscard]] bool goalOrderLess(const Goal& a, const Goal& b);
    [[nodiscard]] std::string urgencyName(Urgency urgency);   // "", "watch", "soon", "overdue"
    // Pure: hands `balance` to the goals in waterfall order (a goal gets min(what is left, its amount); a gift gets nothing).
    [[nodiscard]] std::vector<WaterfallEntry> allocateWaterfall(Money balance, std::vector<Goal> goals);
    [[nodiscard]] PotWaterfall evaluatePotWaterfall(const Pot& pot, std::vector<Goal> openGoals, const Date& today);

    // What buying a goal did.
    struct BuyResult {
        Money       price = 0;
        Money       fee = 0;         // the pot wallet's spending tariff, charged once (goals in a pot only)
        Money       swept = 0;       // what was left in the pot and moved to Main savings
        bool        potClosed = false;
        std::string potName;
    };
    // Whether a finished goal pot is swept and closed, or left open.
    enum class CloseOut { Sweep, LeaveOpen };

    // What happened to goals that reached their date.
    struct GoalsDue {
        std::vector<Goal>        bought;     // bought automatically just now
        std::vector<Goal>        waiting;    // due, and waiting for the person to decide
        std::vector<std::string> problems;
    };

    // A target you save towards, tracked against a pot. It reads the pot's balance,
    // so nothing is stored twice.
    struct Fund {
        FundId      id = 0;
        std::string name;
        Money       target = 0;
        PotId       potId = 0;
        std::string potName;
        Money       balance = 0;
        std::optional<Date> targetDate;   // when you want to have saved it by
    };
    // Where a fund stands against its date. Overdue means the date has passed and the target is not reached.
    struct FundProgress {
        bool  reached = false;          // the pot holds the target
        bool  overdue = false;
        int   daysLeft = 0;             // negative once overdue
        Money neededPerMonth = 0;       // to get there by the date (0 when reached, overdue, or with no date)
    };
    [[nodiscard]] FundProgress fundProgress(const Fund& fund, const Date& today);
    // Created and owned by Pesa. Use it through app.goals().
    class Goals {
    public:
        Goals(detail::Database& db, const Settings& settings) noexcept : db_(db), settings_(settings) {}

        // ---- purchase goals ----
        GoalId add(const NewGoal& goal);
        void   edit(GoalId id, const GoalEdit& changes);   // a bought goal cannot be changed
        void   remove(GoalId id);                          // soft delete: hides it, frees its name

        [[nodiscard]] std::optional<Goal>  find(GoalId id) const;
        // Goals still to buy, by priority; or, with `bought`, the ones you bought (newest first).
        [[nodiscard]] std::vector<Goal>    list(bool bought = false) const;
        [[nodiscard]] std::vector<GoalStatus> statuses(const Date& today) const;   // open goals, with covered/short

        // Marks a goal bought and moves the money, in one step. A gift moves nothing.
        // `pot` is the pot a savings purchase comes out of (Main savings when empty).
        // A goal that lives in a pot always comes out of THAT pot (naming another one is refused), plus the spending
        // tariff of the pot's wallet, once. When it was the last open goal of its pot, the leftover moves to Main
        // savings and the pot is closed (history kept), unless `closeOut` is LeaveOpen.
        BuyResult buy(GoalId id, BuyMethod method, const Date& date, std::optional<PotId> pot = std::nullopt,
                      std::optional<Money> actualAmount = std::nullopt,   // empty = the goal's own amount
                      CloseOut closeOut = CloseOut::Sweep);

        // The pot that would be closed if this goal were bought now (it is the last open goal there), for a prompt.
        [[nodiscard]] std::optional<Pot> potClosingWith(GoalId id) const;

        // The waterfall of one pot, and of every open pot that has goals.
        [[nodiscard]] PotWaterfall waterfall(PotId pot, const Date& today) const;
        [[nodiscard]] std::vector<PotWaterfall> waterfalls(const Date& today) const;

        // On launch: goals whose date has come. Those set to buy themselves are bought;
        // the rest are listed so the person can decide.
        GoalsDue processDue(const Date& today);

        // ---- fund goals ----
        FundId addFund(std::string_view name, Money target, PotId pot, std::optional<Date> targetDate = std::nullopt);
        void   setFundDate(FundId id, std::optional<Date> targetDate);   // empty removes the date
        void   removeFund(FundId id);
        [[nodiscard]] std::vector<Fund> funds() const;

    private:
        detail::Database& db_;
        const Settings&   settings_;
    };

} // namespace pesa
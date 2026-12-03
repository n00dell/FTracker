//
// Created by lee on 12/3/26.
//

// FTracker/core/include/pesa/debts.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/income.h>   // Frequency: the same "how often" words income sources use

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {

    // The numbers are stored in the file, so never renumber them.
    enum class DebtDirection : int { OwedToYou = 0, YouOwe = 1 };
    enum class DebtStatus : int { Active = 0, Settled = 1 };

    // Passed where a pot is expected, it means "earned, not a pot". (A real pot id is never 0.)
    // It lets a person override a debt's default pot and say "this one comes from earned".
    inline constexpr PotId kEarnedPot = 0;

    // Which debts a list() call returns.
    enum class DebtFilter { Active, Settled, All };

    struct Debt {
        DebtId                 id = 0;
        DebtDirection          direction = DebtDirection::OwedToYou;
        std::string            who;                  // the person or organisation ("Joe", "Sacco loan")
        Money                  total = 0;
        Money                  paid = 0;             // only grows when money really moves
        std::optional<Money>   usualPayment;         // empty = no plan agreed
        Frequency              frequency = Frequency::OneOff;
        std::optional<Date>    nextDue;              // empty = no date: Pesa never asks
        std::optional<Date>    snoozedOn;            // "not yet": not asked again today
        std::optional<PotId>   defaultPot;           // empty = earned
        std::string            defaultPotName;       // "Earned" or the pot's name
        DebtStatus             status = DebtStatus::Active;
        Date                   createdOn;

        [[nodiscard]] Money balanceLeft() const { return total - paid; }
        [[nodiscard]] bool  isSettled() const { return status == DebtStatus::Settled; }
    };

    struct NewDebt {
        DebtDirection        direction = DebtDirection::OwedToYou;
        std::string          who;
        Money                total = 0;
        std::optional<Money> usualPayment;
        Frequency            frequency = Frequency::OneOff;
        std::optional<Date>  nextDue;
        std::optional<PotId> defaultPot;     // empty = earned
        // "I just lent this out" (owed to you) / "I just received this money" (you owe):
        // the money moves today, from or into `defaultPot` (or earned). Off = a debt that already existed.
        bool                 moveMoneyNow = false;
    };

    // One payment, as the history shows it.
    struct DebtPayment {
        std::int64_t         id = 0;
        DebtId               debtId = 0;
        Date                 date;
        Money                amount = 0;
        std::optional<PotId> potId;          // empty = earned
        std::string          potName;        // "Earned" or the pot's name
        std::string          note;
    };

    // What one payment did, so the CLI and GUI can tell the person.
    struct DebtPaid {
        std::string         who;
        Money               amount = 0;
        std::string         potName;          // where the money went to / came from
        Money               balanceLeft = 0;
        bool                settled = false;
        std::optional<Date> nextDue;          // when the next payment is expected (a plan that repeats)
    };

    // Joe paid you, and you handed (part of) it straight on to a debt you owe.
    struct PassThroughResult {
        std::string from;                     // who paid you
        std::string to;                       // who you paid on
        Money       received = 0;             // what arrived
        Money       routed = 0;               // what went on to the debt you owe
        Money       remainder = 0;            // what you kept (received - routed)
        std::string remainderGoesTo;          // "Earned" or a pot's name; empty when nothing is left over
        bool        fromSettled = false;
        bool        toSettled = false;
    };

    // What you are owed, what you owe, and the difference. Information only: it is not counted
    // in earned remaining or savings until money actually moves.
    struct DebtPosition {
        Money owedToYou = 0;
        Money youOwe = 0;
        [[nodiscard]] Money net() const { return owedToYou - youOwe; }
    };

    // Created and owned by Pesa. Use it through app.debts().
    //
    // A debt never changes earned or savings by itself. Money moves only when you create a debt with
    // `moveMoneyNow`, or record a payment. "Earned" money in and out goes the same way as everywhere
    // else in Pesa: money in is a line of this period's income, money out is a one-off entry.
    class Debts {
    public:
        explicit Debts(detail::Database& db) noexcept : db_(db) {}

        DebtId add(const NewDebt& debt, const Date& today);

        // Someone pays you back (debt owed to you). `amount` empty = the usual payment, else what is left.
        // `pot` empty = the debt's own pot (earned unless set). Settles the debt when nothing is left.
        DebtPaid received(DebtId id, std::optional<Money> amount, std::optional<PotId> pot, const Date& today);

        // You pay a debt you owe. Same defaults as received().
        DebtPaid pay(DebtId id, std::optional<Money> amount, std::optional<PotId> pot, const Date& today);

        // `received` came in from the debt owed to you; `routed` of it (empty = as much as the other debt
        // needs, at most `received`) went on to the debt you owe; the rest goes to `remainderPot`
        // (empty = earned). One transaction: all of it, or none of it.
        PassThroughResult passThrough(DebtId owedToYou, DebtId youOwe, Money received,
                                      std::optional<Money> routed, std::optional<PotId> remainderPot,
                                      const Date& today);

        // Moves a repeating debt to its next date without any money. Returns that date.
        Date skip(DebtId id, const Date& today);
        // "Not yet": asked again tomorrow.
        void notYet(DebtId id, const Date& today);
        void remove(DebtId id);   // soft delete: hides it, keeps the history

        [[nodiscard]] std::optional<Debt> find(DebtId id) const;
        [[nodiscard]] std::vector<Debt>   list(DebtFilter filter = DebtFilter::Active) const;
        // Active debts whose date has come and that were not put off today: the questions to ask.
        [[nodiscard]] std::vector<Debt>   due(const Date& today) const;
        [[nodiscard]] std::vector<DebtPayment> payments(DebtId id) const;   // oldest first
        [[nodiscard]] DebtPosition        position() const;                  // active debts only

    private:
        detail::Database& db_;
    };

} // namespace pesa

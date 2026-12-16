// FTracker/core/include/pesa/savings.h
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>
#include <pesa/wallets.h>   // FeeSource

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {
    // Open = spendable. Locked = withdrawing early is allowed, but the UI should warn.
    // Tied = contributions only (like a Sacco).
    enum class PotKind : int { Open = 0, Locked = 1, Tied = 2 };

    // Why money moved. The numbers are stored in the file, so never renumber them.
    enum class LedgerKind : int {
        OpeningBalance = 0,
        PeriodRemainder = 1, // the leftover of a closed period
        AddedToSavings = 2,
        MovedToEarned = 3,
        ExpenseCover = 4, // an entry paid from savings
        GoalPurchase    = 5,   // a goal bought from savings
        DebtOut = 6, // money that left a pot for a debt (lent out, or a payment you made)
        DebtIn = 7, // money that entered a pot from a debt (borrowed, or a repayment you received)
        SetAside = 8, // money set aside from an earned wallet into a pot
        GoalFee = 9, // the spending tariff of the wallet a goal pot lives in, charged once when the goal is bought
        PotSweep = 10, // what is left in a pot when it is closed (out of it, into Main savings)
    };

    // Named "ledgerKindName", not "toString": doctest calls toString() on values it prints,
    // and a same-named function in our namespace would hijack that call.
    [[nodiscard]] std::string ledgerKindName(LedgerKind kind); // "Period remainder"

    struct Pot {
        PotId id = 0;
        std::string name;
        PotKind kind = PotKind::Open;
        bool isMain = false; // "Main savings": built in, the pot that covers expenses
        Money balance = 0; // the sum of its ledger lines (can go below 0: nothing is blocked)
        PotId walletId = 0; // the earned wallet this pot physically lives in
        std::string walletName;
        bool archived = false; // closed: hidden from normal lists, ledger history kept
    };

    struct LedgerLine {
        LedgerId id = 0;
        Date date;
        PotId potId = 0;
        std::string potName;
        Money amount = 0; // + into the pot, - out of it
        LedgerKind kind = LedgerKind::AddedToSavings;
        std::string note;
        std::optional<EntryId> entryId; // the entry it pays for, if any
    };

    // One "set money aside" move, as the history shows it.
    struct SetAside {
        std::int64_t id = 0;
        Date date;
        PotId potId = 0;
        std::string potName;
        PotId sourceWalletId = 0;
        std::string sourceWalletName;
        Money amount = 0;
        Money fee = 0;
        bool sameWallet = false; // a logical earmark inside one wallet: always free
        FeeSource feeSource = FeeSource::WalletTariff;
    };

    struct SetAsideResult {
        std::int64_t id = 0;
        Money amount = 0;
        Money fee = 0;
        bool sameWallet = false;
        FeeSource feeSource = FeeSource::WalletTariff;
        std::string potName;
        std::string sourceName;
        std::string potWalletName;
    };

    // Created and owned by Pesa. Use it through app.savings().
    // Savings is stored, not cached: every balance is the sum of ledger lines.
    class Savings {
    public:
        explicit Savings(detail::Database &db) noexcept : db_(db) {
        }

        // `wallet` is the earned wallet the pot lives in (the default wallet when empty).
        PotId addPot(std::string_view name, PotKind kind = PotKind::Open, std::optional<PotId> wallet = std::nullopt);

        // Moves a pot to another wallet. Only while the pot has no money history: afterwards, move money with setAside.
        void setPotWallet(PotId pot, PotId wallet);

        [[nodiscard]] PotId mainPot() const;

        [[nodiscard]] std::optional<Pot> findPot(PotId id) const;

        // Main first, with balances. Closed (archived) pots only come back when asked for.
        [[nodiscard]] std::vector<Pot> pots(bool includeArchived = false) const;
        [[nodiscard]] Money total() const; // all pots together
        [[nodiscard]] std::vector<LedgerLine> ledger() const; // oldest first

        // Money you set aside (a gift, a bonus).
        void add(const Date &date, PotId pot, Money amount, std::string_view note,
                 LedgerKind kind = LedgerKind::AddedToSavings);

        // Takes money out of a pot and adds it to THIS period's income, so daily spending
        // keeps cutting from earned. A pot with too little is allowed to go below 0; the
        // caller should warn first (and warn about a locked pot).
        void moveToEarned(const Date &date, PotId pot, Money amount);

        // "Set money aside": takes `amount` out of an earned wallet (default: the pot's own wallet) and puts it in a pot.
        //  - same wallet as the pot: a logical earmark, fee 0 (nothing was really sent anywhere);
        //  - another wallet: a cross-wallet move. The fee comes once from your `feeOverride`, else the
        //    (source, pot's wallet) link, else the source wallet's own tariff.
        // The principal leaves earned as one ordinary one-off entry ("Set aside: <pot>"), so earned goes down, and any fee
        // is its own "Fee: ..." line. Reports leave the principal out of spending (it is not spent) and count the fee.
        SetAsideResult setAside(const Date &date, PotId pot, Money amount, std::optional<PotId> sourceWallet = std::nullopt,
                                std::optional<Money> feeOverride = std::nullopt);
        void undoSetAside(std::int64_t id); // puts the money back in the wallet; the fee entry goes too
        [[nodiscard]] std::vector<SetAside> setAsides(int limit = 50) const; // newest first

        // Closes a pot: its balance (any sign) moves to `sweepTo` (default Main savings) and the pot is archived,
        // keeping its ledger lines. Main savings cannot be closed. Returns what was moved.
        Money closePot(PotId pot, const Date &date, std::optional<PotId> sweepTo = std::nullopt);

    private:
        detail::Database &db_;
    };
} // namespace pesa
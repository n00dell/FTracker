// FTracker/core/include/pesa/wallets.h
// Earned wallets (M-Pesa, Cash, Bank ...) and the transaction fees that come with them.
#pragma once

#include <pesa/common.h>
#include <pesa/date.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pesa {
    // The numbers are stored in the file, so never renumber them.
    enum class FeeKind : int { None = 0, Flat = 1, Percent = 2, Tiered = 3 };

    // One band of a tiered tariff: payments from `from` to `to` (both included) cost `fee`.
    // An empty `to` means "and above" (only the last band may be open).
    struct FeeTier {
        Money from = 0;
        std::optional<Money> to;
        Money fee = 0;
    };

    // What it costs to send money out of a wallet. Like Schedule, a FeeSchedule that exists is always
    // valid, so the rest of the code never has to re-check it. Build one with a factory below.
    class FeeSchedule {
    public:
        FeeSchedule() = default; // no fee

        [[nodiscard]] static FeeSchedule none() { return {}; }
        [[nodiscard]] static FeeSchedule flat(Money fee); // the same fee for every payment
        [[nodiscard]] static FeeSchedule percent(int basisPoints); // 100 = 1%, rounded UP to a whole KES
        [[nodiscard]] static FeeSchedule tiered(std::vector<FeeTier> tiers); // bands that follow each other with no gaps
        // Safaricom's send-money tariff (free up to 100, then 7, 13, 23 ... 108). Tariffs change, so
        // check it against safaricom.co.ke now and then; 'pot fee <wallet> --tier ...' overrides it.
        [[nodiscard]] static FeeSchedule mpesaSendMoney();
        // Rebuilds a schedule from what the database stores.
        [[nodiscard]] static FeeSchedule fromStored(FeeKind kind, Money flat, int basisPoints,
                                                    std::vector<FeeTier> tiers);

        [[nodiscard]] FeeKind kind() const { return kind_; }
        [[nodiscard]] Money flatFee() const { return flat_; }
        [[nodiscard]] int percentBasisPoints() const { return basisPoints_; }
        [[nodiscard]] const std::vector<FeeTier> &tiers() const { return tiers_; }

        // The fee for ONE payment of `amount`. An amount above the last band pays the last band's fee.
        [[nodiscard]] Money feeFor(Money amount) const;

        [[nodiscard]] std::string describe() const; // "no fees", "KES 7 each", "1.5% each", "tiered (12 bands, KES 0 to 108)"

    private:
        FeeKind kind_ = FeeKind::None;
        Money flat_ = 0;
        int basisPoints_ = 0;
        std::vector<FeeTier> tiers_;
    };

    struct Wallet {
        PotId id = 0;
        std::string name;
        bool isDefault = false; // exactly one wallet is the default
        FeeSchedule fee;
        Money balance = 0; // this period's income into it, minus what was paid out of it (can go below 0)
    };

    // Created and owned by Pesa. Use it through app.wallets().
    //
    // Earned money is split into wallets. Wallets share the `pots` table with savings pots (a column says
    // which is which) but they are kept apart in the code: savings().pots() only ever lists savings pots.
    // Invariant: the balances of all wallets add up to the open period's earned remaining.
    class Wallets {
    public:
        explicit Wallets(detail::Database &db) noexcept : db_(db) {
        }

        PotId add(std::string_view name, const FeeSchedule &fee = {}, bool makeDefault = false);

        // Entries, income and "I got paid" use the default wallet unless you name another.
        void setDefault(PotId id);

        // Applies to payments recorded from now on. Fee lines already posted keep what they were.
        void setFee(PotId id, const FeeSchedule &fee); // FeeSchedule{} removes the fee

        [[nodiscard]] PotId defaultWallet() const;
        [[nodiscard]] std::optional<Wallet> find(PotId id, const Date &today) const;
        [[nodiscard]] std::vector<Wallet> list(const Date &today) const; // default first
        [[nodiscard]] Money total(const Date &today) const; // all wallets together

    private:
        detail::Database &db_;
    };
} // namespace pesa
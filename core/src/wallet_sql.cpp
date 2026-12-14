// FTracker/core/src/wallet_sql.cpp
#include "wallet_sql.h"

namespace pesa::detail {
    PotId defaultWalletId(Database &db) {
        auto st = db.prepare("SELECT id FROM pots WHERE pool = 1 AND is_default = 1");
        if (!st.step()) throw Error("There is no default wallet.");
        return st.integer(0);
    }

    std::string requireWallet(Database &db, PotId id) {
        auto st = db.prepare("SELECT name, pool FROM pots WHERE id = ?");
        st.bind(1, id);
        if (!st.step()) throw Error("No wallet with id " + std::to_string(id) + ".");
        if (st.integer(1) == 0) throw Error("'" + st.text(0) + "' is a savings pot, not an earned wallet.");
        return st.text(0);
    }

    FeeSchedule loadFee(Database &db, PotId wallet) {
        FeeKind kind = FeeKind::None;
        Money flat = 0;
        int basisPoints = 0;
        {
            auto st = db.prepare("SELECT fee_kind, fee_flat, fee_percent_bp FROM pots WHERE id = ?");
            st.bind(1, wallet);
            if (!st.step()) return {};
            kind = static_cast<FeeKind>(st.integer(0));
            flat = st.integer(1);
            basisPoints = static_cast<int>(st.integer(2));
        } // finished before the next query starts

        std::vector<FeeTier> tiers;
        if (kind == FeeKind::Tiered) {
            auto st = db.prepare("SELECT min_amount, max_amount, fee FROM pot_fee_tiers "
                                 "WHERE pot_id = ? ORDER BY min_amount");
            st.bind(1, wallet);
            while (st.step()) {
                FeeTier tier{.from = st.integer(0), .to = std::nullopt, .fee = st.integer(2)};
                if (!st.isNull(1)) tier.to = st.integer(1);
                tiers.push_back(tier);
            }
        }
        return FeeSchedule::fromStored(kind, flat, basisPoints, std::move(tiers));
    }

    FeeSchedule loadLinkFee(Database &db, std::int64_t link) {
        FeeKind kind = FeeKind::None;
        Money flat = 0;
        int basisPoints = 0;
        {
            auto st = db.prepare("SELECT fee_kind, fee_flat, fee_percent_bp FROM wallet_links WHERE id = ?");
            st.bind(1, link);
            if (!st.step()) return {};
            kind = static_cast<FeeKind>(st.integer(0));
            flat = st.integer(1);
            basisPoints = static_cast<int>(st.integer(2));
        }
        std::vector<FeeTier> tiers;
        if (kind == FeeKind::Tiered) {
            auto st = db.prepare("SELECT min_amount, max_amount, fee FROM wallet_link_tiers "
                                 "WHERE link_id = ? ORDER BY min_amount");
            st.bind(1, link);
            while (st.step()) {
                FeeTier tier{.from = st.integer(0), .to = std::nullopt, .fee = st.integer(2)};
                if (!st.isNull(1)) tier.to = st.integer(1);
                tiers.push_back(tier);
            }
        }
        return FeeSchedule::fromStored(kind, flat, basisPoints, std::move(tiers));
    }

    Money walletBalance(Database &db, PotId wallet, const Date &today) {
        // Two sub-selects: money in (the open period's income lines) and money out (earned entries since the
        // period started, up to today). No open period: the second sub-select finds nothing and both are 0.
        auto st = db.prepare(
            "SELECT COALESCE((SELECT SUM(i.amount) FROM income i JOIN periods p ON p.id = i.period_id "
            "                 WHERE p.end_date IS NULL AND i.pot_id = ?1), 0) "
            "     - COALESCE((SELECT SUM(e.amount) FROM entries e "
            "                 WHERE e.funded_from = 0 AND e.kind != 3 AND e.pot_id = ?1 "
            "                 AND e.date >= (SELECT start_date FROM periods WHERE end_date IS NULL) "
            "                 AND e.date <= ?2), 0) "
            "     + COALESCE((SELECT SUM(t.amount) FROM wallet_transfers t WHERE t.to_wallet_id = ?1 "
            "                 AND t.date >= (SELECT start_date FROM periods WHERE end_date IS NULL) "
            "                 AND t.date <= ?2), 0) "
            "     - COALESCE((SELECT SUM(t.amount) FROM wallet_transfers t WHERE t.from_wallet_id = ?1 "
            "                 AND t.date >= (SELECT start_date FROM periods WHERE end_date IS NULL) "
            "                 AND t.date <= ?2), 0)");
        st.bind(1, wallet).bind(2, today.toString());
        st.step();
        return st.integer(0);
    }

    Money syncFee(Database &db, EntryId entry) {
        // The old fee line always goes first; a new one is added below if the entry still earns a fee.
        db.prepare("DELETE FROM entries WHERE fee_for = ?").bind(1, entry).run();

        std::string date, name;
        Money amount = 0;
        PotId wallet = 0;
        std::optional<Money> feeOverride; // a fee typed by hand (--fee) instead of the wallet's tariff
        {
            auto st = db.prepare("SELECT date, name, amount, kind, funded_from, pot_id, rule_id, fee_for, fee_override "
                                 "FROM entries WHERE id = ?");
            st.bind(1, entry);
            if (!st.step()) return 0;
            const bool skipped = st.integer(3) == 3;
            const bool fromEarned = st.integer(4) == 0;
            const bool postedByRule = !st.isNull(6);
            const bool isFeeLine = !st.isNull(7);
            if (skipped || !fromEarned || st.isNull(5) || postedByRule || isFeeLine) return 0;
            date = st.text(0);
            name = st.text(1);
            amount = st.integer(2);
            wallet = st.integer(5);
            if (!st.isNull(8)) feeOverride = st.integer(8);
        }

        const Money fee = feeOverride ? *feeOverride : loadFee(db, wallet).feeFor(amount);
        if (fee <= 0) return 0;

        // kind 2 = "added by hand": a fee is a real expense, not something a rule posted.
        db.prepare("INSERT INTO entries(date, name, amount, kind, funded_from, pot_id, fee_for) "
                   "VALUES (?, ?, ?, 2, 0, ?, ?)")
                .bind(1, date).bind(2, "Fee: " + name).bind(3, fee).bind(4, wallet).bind(5, entry).run();
        return fee;
    }
} // namespace pesa::detail
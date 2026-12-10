//
// Created by lee on 12/10/26.
//
// FTracker/core/src/wallets.cpp
#include <pesa/wallets.h>

#include "db.h"
#include "log_sql.h"
#include "util.h"
#include "wallet_sql.h"

#include <algorithm>

namespace pesa {
    // ---------------- FeeSchedule ----------------

    FeeSchedule FeeSchedule::flat(Money fee) {
        detail::requirePositive(fee);
        FeeSchedule s;
        s.kind_ = FeeKind::Flat;
        s.flat_ = fee;
        return s;
    }

    FeeSchedule FeeSchedule::percent(int basisPoints) {
        if (basisPoints < 1 || basisPoints > 10000) throw Error("A percentage fee must be between 0.01% and 100%.");
        FeeSchedule s;
        s.kind_ = FeeKind::Percent;
        s.basisPoints_ = basisPoints;
        return s;
    }

    FeeSchedule FeeSchedule::tiered(std::vector<FeeTier> tiers) {
        if (tiers.empty()) throw Error("A tiered fee needs at least one band.");
        for (std::size_t i = 0; i < tiers.size(); ++i) {
            const FeeTier &t = tiers[i];
            const bool last = i + 1 == tiers.size();
            if (t.from < 0 || t.fee < 0) throw Error("Amounts and fees cannot be negative.");
            if (!t.to && !last) throw Error("Only the last band can be open ended.");
            if (t.to && *t.to < t.from) {
                throw Error("The band " + formatMoney(t.from) + "-" + formatMoney(*t.to) + " ends before it starts.");
            }
            if (i > 0 && t.from != *tiers[i - 1].to + 1) {
                throw Error("Bands must follow each other with no gaps: " + formatMoney(*tiers[i - 1].to + 1) +
                            " should come after " + formatMoney(*tiers[i - 1].to) + ".");
            }
        }
        FeeSchedule s;
        s.kind_ = FeeKind::Tiered;
        s.tiers_ = std::move(tiers);
        return s;
    }

    FeeSchedule FeeSchedule::mpesaSendMoney() {
        return tiered({
            {0, 100, 0}, {101, 500, 7}, {501, 1000, 13}, {1001, 1500, 23}, {1501, 2500, 33},
            {2501, 3500, 53}, {3501, 5000, 57}, {5001, 7500, 78}, {7501, 10000, 90},
            {10001, 15000, 100}, {15001, 20000, 105}, {20001, 250000, 108},
        });
    }

    FeeSchedule FeeSchedule::fromStored(FeeKind kind, Money flatFee, int basisPoints, std::vector<FeeTier> tiers) {
        switch (kind) {
            case FeeKind::None: return none();
            case FeeKind::Flat: return flat(flatFee);
            case FeeKind::Percent: return percent(basisPoints);
            case FeeKind::Tiered: return tiered(std::move(tiers));
        }
        return none();
    }

    Money FeeSchedule::feeFor(Money amount) const {
        if (amount <= 0) return 0;
        switch (kind_) {
            case FeeKind::None: return 0;
            case FeeKind::Flat: return flat_;
            case FeeKind::Percent: return (amount * basisPoints_ + 9999) / 10000; // rounded up: never undercharge
            case FeeKind::Tiered:
                if (amount < tiers_.front().from) return 0;
                for (const FeeTier &t: tiers_) {
                    if (amount >= t.from && (!t.to || amount <= *t.to)) return t.fee;
                }
                return tiers_.back().fee; // above the last band
        }
        return 0;
    }

    namespace {
        // 150 -> "1.5", 5 -> "0.05", 200 -> "2"
        std::string percentText(int basisPoints) {
            std::string out = std::to_string(basisPoints / 100);
            if (const int cents = basisPoints % 100; cents != 0) {
                std::string frac = (cents < 10 ? "0" : "") + std::to_string(cents);
                if (frac.back() == '0') frac.pop_back();
                out += "." + frac;
            }
            return out;
        }
    } // namespace

    std::string FeeSchedule::describe() const {
        switch (kind_) {
            case FeeKind::None: return "no fees";
            case FeeKind::Flat: return "KES " + formatMoney(flat_) + " each";
            case FeeKind::Percent: return percentText(basisPoints_) + "% each";
            case FeeKind::Tiered: {
                const auto [lo, hi] = std::ranges::minmax(tiers_, {}, &FeeTier::fee);
                return "tiered (" + std::to_string(tiers_.size()) + " bands, KES " + formatMoney(lo.fee) + " to " +
                       formatMoney(hi.fee) + ")";
            }
        }
        return "";
    }

    // ---------------- Wallets ----------------

    namespace {
        // Replaces a wallet's fee setup. Call it inside a Transaction.
        void storeFee(detail::Database &db, PotId wallet, const FeeSchedule &fee) {
            db.prepare("UPDATE pots SET fee_kind = ?, fee_flat = ?, fee_percent_bp = ? WHERE id = ?")
                    .bind(1, static_cast<std::int64_t>(fee.kind()))
                    .bind(2, fee.flatFee())
                    .bind(3, static_cast<std::int64_t>(fee.percentBasisPoints()))
                    .bind(4, wallet)
                    .run();
            db.prepare("DELETE FROM pot_fee_tiers WHERE pot_id = ?").bind(1, wallet).run();
            for (const FeeTier &t: fee.tiers()) {
                auto insert = db.prepare("INSERT INTO pot_fee_tiers(pot_id, min_amount, max_amount, fee) VALUES (?, ?, ?, ?)");
                insert.bind(1, wallet).bind(2, t.from);
                if (t.to) insert.bind(3, *t.to);
                else insert.bindNull(3);
                insert.bind(4, t.fee).run();
            }
        }

        // One default at a time: clear the old one first (a unique index enforces it).
        void makeDefault(detail::Database &db, PotId wallet) {
            db.prepare("UPDATE pots SET is_default = 0 WHERE pool = 1 AND is_default = 1").run();
            db.prepare("UPDATE pots SET is_default = 1 WHERE id = ?").bind(1, wallet).run();
        }
    } // namespace

    PotId Wallets::add(std::string_view rawName, const FeeSchedule &fee, bool asDefault) {
        const std::string name = detail::cleanName(rawName, "A wallet name cannot be empty.");
        detail::Transaction tx(db_);
        {
            auto st = db_.prepare("SELECT 1 FROM pots WHERE name = ?"); // wallets and savings pots share names
            st.bind(1, name);
            if (st.step()) throw Error("A pot or wallet named '" + name + "' already exists.");
        }
        db_.prepare("INSERT INTO pots(name, kind, is_main, sort_order, pool) "
                    "VALUES (?, 0, 0, COALESCE((SELECT MAX(sort_order) FROM pots), 0) + 1, 1)")
                .bind(1, name).run();
        const PotId id = db_.lastInsertId();
        storeFee(db_, id, fee);
        if (asDefault) makeDefault(db_, id);
        detail::writeLog(db_, LogKind::Edit, "New wallet: " + name + " (" + fee.describe() + ")" +
                                             (asDefault ? ", now the default" : ""));
        tx.commit();
        return id;
    }

    void Wallets::setDefault(PotId id) {
        detail::Transaction tx(db_);
        const std::string name = detail::requireWallet(db_, id);
        makeDefault(db_, id);
        detail::writeLog(db_, LogKind::Edit, "Default wallet is now " + name);
        tx.commit();
    }

    void Wallets::setFee(PotId id, const FeeSchedule &fee) {
        detail::Transaction tx(db_);
        const std::string name = detail::requireWallet(db_, id);
        storeFee(db_, id, fee);
        detail::writeLog(db_, LogKind::Edit, "Fee for " + name + ": " + fee.describe());
        tx.commit();
    }

    PotId Wallets::defaultWallet() const { return detail::defaultWalletId(db_); }

    std::vector<Wallet> Wallets::list(const Date &today) const {
        std::vector<Wallet> out;
        {
            auto st = db_.prepare("SELECT id, name, is_default FROM pots WHERE pool = 1 "
                                  "ORDER BY is_default DESC, sort_order, id");
            while (st.step()) out.push_back(Wallet{.id = st.integer(0), .name = st.text(1), .isDefault = st.integer(2) != 0});
        } // the list is finished before we ask about each wallet
        for (Wallet &w: out) {
            w.fee = detail::loadFee(db_, w.id);
            w.balance = detail::walletBalance(db_, w.id, today);
        }
        return out;
    }

    std::optional<Wallet> Wallets::find(PotId id, const Date &today) const {
        for (Wallet &w: list(today)) {
            if (w.id == id) return std::move(w);
        }
        return std::nullopt;
    }

    Money Wallets::total(const Date &today) const {
        Money sum = 0;
        for (const Wallet &w: list(today)) sum += w.balance;
        return sum;
    }
} // namespace pesa
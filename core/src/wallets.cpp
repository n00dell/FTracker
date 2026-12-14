// FTracker/core/src/wallets.cpp
#include <pesa/wallets.h>

#include "db.h"
#include "entry_sql.h"
#include "log_sql.h"
#include "util.h"
#include "wallet_sql.h"

#include <algorithm>
#include <cctype>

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

    // ---------------- wallet types and fee sources ----------------

    std::string walletTypeName(WalletType type) {
        switch (type) {
            case WalletType::Cash: return "Cash";
            case WalletType::Bank: return "Bank";
            case WalletType::MobileMoney: return "Mobile Money";
            case WalletType::Digital: return "Digital";
            case WalletType::Other: return "Other";
        }
        return "Other";
    }

    std::optional<WalletType> parseWalletType(std::string_view text) {
        std::string key;
        for (const char c: text) {
            if (std::isalnum(static_cast<unsigned char>(c))) key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (key == "cash") return WalletType::Cash;
        if (key == "bank") return WalletType::Bank;
        if (key == "mobile" || key == "mobilemoney" || key == "momo") return WalletType::MobileMoney;
        if (key == "digital") return WalletType::Digital;
        if (key == "other") return WalletType::Other;
        return std::nullopt;
    }

    std::string feeSourceName(FeeSource source) {
        switch (source) {
            case FeeSource::Override: return "override";
            case FeeSource::Link: return "link";
            case FeeSource::WalletTariff: return "wallet";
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

        // Replaces the fee setup of a wallet-to-wallet link. Call it inside a Transaction.
        void storeLinkFee(detail::Database &db, std::int64_t link, const FeeSchedule &fee) {
            db.prepare("UPDATE wallet_links SET fee_kind = ?, fee_flat = ?, fee_percent_bp = ? WHERE id = ?")
                    .bind(1, static_cast<std::int64_t>(fee.kind()))
                    .bind(2, fee.flatFee())
                    .bind(3, static_cast<std::int64_t>(fee.percentBasisPoints()))
                    .bind(4, link)
                    .run();
            db.prepare("DELETE FROM wallet_link_tiers WHERE link_id = ?").bind(1, link).run();
            for (const FeeTier &t: fee.tiers()) {
                auto insert = db.prepare("INSERT INTO wallet_link_tiers(link_id, min_amount, max_amount, fee) VALUES (?, ?, ?, ?)");
                insert.bind(1, link).bind(2, t.from);
                if (t.to) insert.bind(3, *t.to);
                else insert.bindNull(3);
                insert.bind(4, t.fee).run();
            }
        }

        FeeSource sourceFromText(const std::string &text) {
            if (text == "override") return FeeSource::Override;
            if (text == "link") return FeeSource::Link;
            return FeeSource::WalletTariff;
        }
    } // namespace

    PotId Wallets::add(std::string_view rawName, const FeeSchedule &fee, bool asDefault, WalletType type) {
        const std::string name = detail::cleanName(rawName, "A wallet name cannot be empty.");
        detail::Transaction tx(db_);
        {
            auto st = db_.prepare("SELECT 1 FROM pots WHERE name = ?"); // wallets and savings pots share names
            st.bind(1, name);
            if (st.step()) throw Error("A pot or wallet named '" + name + "' already exists.");
        }
        db_.prepare("INSERT INTO pots(name, kind, is_main, sort_order, pool, wallet_type) "
                    "VALUES (?, 0, 0, COALESCE((SELECT MAX(sort_order) FROM pots), 0) + 1, 1, ?)")
                .bind(1, name).bind(2, static_cast<std::int64_t>(type)).run();
        const PotId id = db_.lastInsertId();
        storeFee(db_, id, fee);
        if (asDefault) makeDefault(db_, id);
        detail::writeLog(db_, LogKind::Edit, "New wallet: " + name + " (" + walletTypeName(type) + ", " + fee.describe() + ")" +
                                             (asDefault ? ", now the default" : ""));
        tx.commit();
        return id;
    }

    void Wallets::setType(PotId id, WalletType type) {
        detail::Transaction tx(db_);
        const std::string name = detail::requireWallet(db_, id);
        db_.prepare("UPDATE pots SET wallet_type = ? WHERE id = ?")
                .bind(1, static_cast<std::int64_t>(type)).bind(2, id).run();
        detail::writeLog(db_, LogKind::Edit, name + " is now a " + walletTypeName(type) + " wallet");
        tx.commit();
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
            auto st = db_.prepare("SELECT id, name, is_default, wallet_type FROM pots WHERE pool = 1 "
                                  "ORDER BY is_default DESC, sort_order, id");
            while (st.step()) {
                Wallet w{.id = st.integer(0), .name = st.text(1), .isDefault = st.integer(2) != 0};
                w.type = static_cast<WalletType>(st.integer(3));
                out.push_back(std::move(w));
            }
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

    // ---------------- wallet-to-wallet tariffs ----------------

    void Wallets::setLink(PotId from, PotId to, const FeeSchedule &fee) {
        if (from == to) throw Error("A link goes from one wallet to a different one.");
        detail::Transaction tx(db_);
        const std::string fromName = detail::requireWallet(db_, from);
        const std::string toName = detail::requireWallet(db_, to);
        std::int64_t id = 0;
        {
            auto st = db_.prepare("SELECT id FROM wallet_links WHERE from_wallet_id = ? AND to_wallet_id = ?");
            st.bind(1, from).bind(2, to);
            if (st.step()) id = st.integer(0);
        }
        if (id == 0) {
            db_.prepare("INSERT INTO wallet_links(from_wallet_id, to_wallet_id) VALUES (?, ?)").bind(1, from).bind(2, to).run();
            id = db_.lastInsertId();
        }
        storeLinkFee(db_, id, fee);
        detail::writeLog(db_, LogKind::Edit, "Transfer tariff " + fromName + " to " + toName + ": " + fee.describe());
        tx.commit();
    }

    void Wallets::removeLink(PotId from, PotId to) {
        detail::Transaction tx(db_);
        std::int64_t id = 0;
        {
            auto st = db_.prepare("SELECT id FROM wallet_links WHERE from_wallet_id = ? AND to_wallet_id = ?");
            st.bind(1, from).bind(2, to);
            if (!st.step()) throw Error("There is no transfer tariff between those wallets.");
            id = st.integer(0);
        }
        db_.prepare("DELETE FROM wallet_link_tiers WHERE link_id = ?").bind(1, id).run();
        db_.prepare("DELETE FROM wallet_links WHERE id = ?").bind(1, id).run();
        detail::writeLog(db_, LogKind::Edit, "Removed the transfer tariff " + detail::requireWallet(db_, from) + " to " +
                                             detail::requireWallet(db_, to));
        tx.commit();
    }

    std::vector<WalletLink> Wallets::links() const {
        std::vector<WalletLink> out;
        {
            auto st = db_.prepare("SELECT l.id, l.from_wallet_id, f.name, l.to_wallet_id, t.name FROM wallet_links l "
                                  "JOIN pots f ON f.id = l.from_wallet_id JOIN pots t ON t.id = l.to_wallet_id "
                                  "ORDER BY f.sort_order, f.id, t.sort_order, t.id");
            while (st.step()) {
                out.push_back(WalletLink{.id = st.integer(0), .fromId = st.integer(1), .toId = st.integer(3),
                                         .fromName = st.text(2), .toName = st.text(4), .fee = {}});
            }
        } // finished before we load each link's fee
        for (WalletLink &l: out) l.fee = detail::loadLinkFee(db_, l.id);
        return out;
    }

    std::optional<WalletLink> Wallets::findLink(PotId from, PotId to) const {
        for (WalletLink &l: links()) {
            if (l.fromId == from && l.toId == to) return std::move(l);
        }
        return std::nullopt;
    }

    // ---------------- transfers ----------------

    TransferFee Wallets::transferFee(PotId from, PotId to, Money amount, std::optional<Money> feeOverride) const {
        if (feeOverride) {
            if (*feeOverride < 0) throw Error("A fee cannot be negative.");
            return {*feeOverride, FeeSource::Override};
        }
        if (const auto link = findLink(from, to)) return {link->fee.feeFor(amount), FeeSource::Link};
        return {detail::loadFee(db_, from).feeFor(amount), FeeSource::WalletTariff}; // no tariff at all: 0
    }

    Transfer Wallets::transfer(const Date &date, PotId from, PotId to, Money amount, std::optional<Money> feeOverride) {
        detail::requirePositive(amount);
        if (from == to) throw Error("Pick two different wallets.");

        detail::Transaction tx(db_);
        const std::string fromName = detail::requireWallet(db_, from);
        const std::string toName = detail::requireWallet(db_, to);
        {
            auto st = db_.prepare("SELECT start_date FROM periods WHERE end_date IS NULL");
            if (!st.step()) throw Error("There is no open period. Run 'setup' first.");
            if (date.toString() < st.text(0)) {
                throw Error("The current period started on " + st.text(0) + ", so a transfer cannot be dated before that.");
            }
        }
        const TransferFee tf = transferFee(from, to, amount, feeOverride);

        db_.prepare("INSERT INTO wallet_transfers(date, from_wallet_id, to_wallet_id, amount, fee, fee_source) "
                    "VALUES (?, ?, ?, ?, ?, ?)")
                .bind(1, date.toString()).bind(2, from).bind(3, to).bind(4, amount).bind(5, tf.fee)
                .bind(6, feeSourceName(tf.source)).run();
        const std::int64_t id = db_.lastInsertId();

        if (tf.fee > 0) {
            // The fee is real money gone, so it is an ordinary entry paid from the wallet the money left.
            detail::ensureDay(db_, date);
            db_.prepare("INSERT INTO entries(date, name, amount, kind, funded_from, pot_id) VALUES (?, ?, ?, 2, 0, ?)")
                    .bind(1, date.toString()).bind(2, "Fee: transfer " + fromName + " to " + toName)
                    .bind(3, tf.fee).bind(4, from).run();
            const std::int64_t entry = db_.lastInsertId();
            db_.prepare("UPDATE wallet_transfers SET fee_entry_id = ? WHERE id = ?").bind(1, entry).bind(2, id).run();
            detail::recalculateDay(db_, date);
        }
        detail::writeLog(db_, LogKind::Edit, "Transferred KES " + formatMoney(amount) + " from " + fromName + " to " +
                                             toName + ", fee KES " + formatMoney(tf.fee) + " (" + feeSourceName(tf.source) + ")");
        tx.commit();
        return Transfer{id, date, from, to, fromName, toName, amount, tf.fee, tf.source};
    }

    void Wallets::removeTransfer(std::int64_t id) {
        detail::Transaction tx(db_);
        std::optional<std::int64_t> feeEntry;
        std::string date, fromName, toName;
        Money amount = 0;
        {
            auto st = db_.prepare("SELECT t.date, f.name, o.name, t.amount, t.fee_entry_id FROM wallet_transfers t "
                                  "JOIN pots f ON f.id = t.from_wallet_id JOIN pots o ON o.id = t.to_wallet_id WHERE t.id = ?");
            st.bind(1, id);
            if (!st.step()) throw Error("No transfer with id " + std::to_string(id) + ".");
            date = st.text(0);
            fromName = st.text(1);
            toName = st.text(2);
            amount = st.integer(3);
            if (!st.isNull(4)) feeEntry = st.integer(4);
        }
        db_.prepare("DELETE FROM wallet_transfers WHERE id = ?").bind(1, id).run();
        if (feeEntry) db_.prepare("DELETE FROM entries WHERE id = ?").bind(1, *feeEntry).run();
        detail::recalculateDay(db_, Date::parse(date));
        detail::writeLog(db_, LogKind::Edit, "Undid the transfer of KES " + formatMoney(amount) + " from " + fromName +
                                             " to " + toName + " (" + date + ")");
        tx.commit();
    }

    std::vector<Transfer> Wallets::transfers(int limit) const {
        if (limit < 1) throw Error("The limit must be at least 1.");
        auto st = db_.prepare("SELECT t.id, t.date, t.from_wallet_id, f.name, t.to_wallet_id, o.name, t.amount, t.fee, t.fee_source "
                              "FROM wallet_transfers t JOIN pots f ON f.id = t.from_wallet_id "
                              "JOIN pots o ON o.id = t.to_wallet_id ORDER BY t.date DESC, t.id DESC LIMIT ?");
        st.bind(1, static_cast<std::int64_t>(limit));
        std::vector<Transfer> out;
        while (st.step()) {
            out.push_back(Transfer{st.integer(0), Date::parse(st.text(1)), st.integer(2), st.integer(4), st.text(3),
                                   st.text(5), st.integer(6), st.integer(7), sourceFromText(st.text(8))});
        }
        return out;
    }
} // namespace pesa
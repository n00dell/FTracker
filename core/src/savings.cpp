//
// Created by lee on 11/25/26.
//
// FTracker/core/src/savings.cpp
#include <pesa/savings.h>
#include "log_sql.h"
#include "db.h"
#include "money_sql.h"
#include "util.h"
#include "wallet_sql.h"

#include <pesa/entries.h>
#include <pesa/wallets.h>

namespace pesa {
    namespace {
        constexpr const char *kSelectPot =
                "SELECT p.id, p.name, p.kind, p.is_main, "
                "COALESCE((SELECT SUM(l.amount) FROM ledger l WHERE l.pot_id = p.id), 0), "
                "COALESCE(p.wallet_id, 0), COALESCE(w.name, ''), p.archived "
                "FROM pots p LEFT JOIN pots w ON w.id = p.wallet_id ";

        Pot readPot(const detail::Statement &st) {
            return Pot{
                .id = st.integer(0),
                .name = st.text(1),
                .kind = static_cast<PotKind>(st.integer(2)),
                .isMain = st.integer(3) != 0,
                .balance = st.integer(4),
                .walletId = st.integer(5),
                .walletName = st.text(6),
                .archived = st.integer(7) != 0,
            };
        }
    } // namespace

    std::string ledgerKindName(LedgerKind kind) {
        switch (kind) {
            case LedgerKind::OpeningBalance: return "Opening balance";
            case LedgerKind::PeriodRemainder: return "Period remainder";
            case LedgerKind::AddedToSavings: return "Added to savings";
            case LedgerKind::MovedToEarned: return "Moved to earned";
            case LedgerKind::ExpenseCover: return "Expense cover";
            case LedgerKind::GoalPurchase:    return "Goal purchase";
            case LedgerKind::DebtOut: return "Debt out";
            case LedgerKind::DebtIn: return "Debt in";
            case LedgerKind::SetAside: return "Set aside";
            case LedgerKind::GoalFee: return "Goal fee";
            case LedgerKind::PotSweep: return "Pot closed";
        }
        return "";
    }

    PotId Savings::addPot(std::string_view rawName, PotKind kind, std::optional<PotId> wallet) {
        const std::string name = detail::cleanName(rawName, "A pot name cannot be empty.");
        detail::Transaction tx(db_);
        {
            auto st = db_.prepare("SELECT 1 FROM pots WHERE name = ?"); // the column ignores upper/lower case
            st.bind(1, name);
            if (st.step()) throw Error("A pot named '" + name + "' already exists.");
        }
        const PotId home = wallet.value_or(detail::defaultWalletId(db_));
        const std::string homeName = detail::requireWallet(db_, home);
        db_.prepare("INSERT INTO pots(name, kind, sort_order, wallet_id) "
                    "VALUES (?, ?, COALESCE((SELECT MAX(sort_order) FROM pots), 0) + 1, ?)")
                .bind(1, name)
                .bind(2, static_cast<std::int64_t>(kind))
                .bind(3, home)
                .run();
        const PotId id = db_.lastInsertId();
        detail::writeLog(db_, LogKind::Savings, "New pot: " + name + " (kept in " + homeName + ")");
        tx.commit();
        return id;
    }

    PotId Savings::mainPot() const { return detail::mainPotId(db_); }

    std::optional<Pot> Savings::findPot(PotId id) const {
        auto st = db_.prepare(std::string(kSelectPot) + "WHERE p.id = ?");
        st.bind(1, id);
        if (!st.step()) return std::nullopt;
        return readPot(st);
    }

    std::vector<Pot> Savings::pots(bool includeArchived) const {
        auto st = db_.prepare(std::string(kSelectPot) + "WHERE p.pool = 0 " +
                              (includeArchived ? "" : "AND p.archived = 0 ") + "ORDER BY p.archived, p.is_main DESC, p.sort_order, p.id");
        std::vector<Pot> out;
        while (st.step()) out.push_back(readPot(st));
        return out;
    }

    Money Savings::total() const {
        auto st = db_.prepare("SELECT COALESCE(SUM(amount), 0) FROM ledger");
        st.step();
        return st.integer(0);
    }

    std::vector<LedgerLine> Savings::ledger() const {
        auto st = db_.prepare("SELECT l.id, l.date, l.pot_id, p.name, l.amount, l.kind, l.note, l.entry_id "
            "FROM ledger l JOIN pots p ON p.id = l.pot_id ORDER BY l.date, l.id");
        std::vector<LedgerLine> out;
        while (st.step()) {
            LedgerLine line;
            line.id = st.integer(0);
            line.date = Date::parse(st.text(1));
            line.potId = st.integer(2);
            line.potName = st.text(3);
            line.amount = st.integer(4);
            line.kind = static_cast<LedgerKind>(st.integer(5));
            line.note = st.text(6);
            if (!st.isNull(7)) line.entryId = st.integer(7);
            out.push_back(std::move(line));
        }
        return out;
    }

    void Savings::add(const Date &date, PotId pot, Money amount, std::string_view note, LedgerKind kind) {
        detail::requirePositive(amount);
        detail::Transaction tx(db_);
        const std::string potName = detail::requirePot(db_, pot);
        detail::insertLedger(db_, date, pot, amount, kind, note);
        detail::writeLog(db_, LogKind::Savings,
                         "Added KES " + formatMoney(amount) + " to " + potName + (note.empty()
                                 ? ""
                                 : ": " + std::string(note)));
        tx.commit();
    }

    void Savings::moveToEarned(const Date &date, PotId pot, Money amount) {
        detail::requirePositive(amount);
        detail::Transaction tx(db_);
        const std::string potName = detail::requirePot(db_, pot);

        PeriodId period = 0;
        {
            auto st = db_.prepare("SELECT id FROM periods WHERE end_date IS NULL");
            if (!st.step()) throw Error("There is no open period. Run 'setup' first.");
            period = st.integer(0);
        }
        detail::insertLedger(db_, date, pot, -amount, LedgerKind::MovedToEarned, "Into this period", period);
        detail::insertIncome(db_, period, date, "From " + potName, amount);
        detail::writeLog(db_, LogKind::Savings, "Moved KES " + formatMoney(amount) + " from " + potName + " to earned");
        tx.commit();
    }

    void Savings::setPotWallet(PotId pot, PotId wallet) {
        detail::Transaction tx(db_);
        const std::string potName = detail::requirePot(db_, pot);
        const std::string walletName = detail::requireWallet(db_, wallet);
        {
            auto st = db_.prepare("SELECT 1 FROM ledger WHERE pot_id = ? LIMIT 1");
            st.bind(1, pot);
            if (st.step()) {
                throw Error("'" + potName + "' already holds money history. Move money into another wallet with "
                            "'savings add --from <wallet>' instead of changing where the pot lives.");
            }
        }
        db_.prepare("UPDATE pots SET wallet_id = ? WHERE id = ?").bind(1, wallet).bind(2, pot).run();
        detail::writeLog(db_, LogKind::Savings, "Pot " + potName + " now lives in " + walletName);
        tx.commit();
    }

    SetAsideResult Savings::setAside(const Date &date, PotId pot, Money amount, std::optional<PotId> sourceWallet,
                                     std::optional<Money> feeOverride) {
        detail::requirePositive(amount);
        if (feeOverride && *feeOverride < 0) throw Error("A fee cannot be negative.");

        detail::Transaction tx(db_);
        const std::string potName = detail::requirePot(db_, pot); // refuses a wallet or a closed pot
        const auto info = findPot(pot);
        const PotId home = info->walletId != 0 ? info->walletId : detail::defaultWalletId(db_);
        const PotId source = sourceWallet.value_or(home);
        const std::string sourceName = detail::requireWallet(db_, source);
        const std::string homeName = detail::requireWallet(db_, home);
        {
            auto st = db_.prepare("SELECT start_date FROM periods WHERE end_date IS NULL");
            if (!st.step()) throw Error("There is no open period. Run 'setup' first.");
            if (date.toString() < st.text(0)) {
                throw Error("The current period started on " + st.text(0) + ", so money cannot be set aside before that.");
            }
        }

        SetAsideResult result;
        result.amount = amount;
        result.potName = potName;
        result.sourceName = sourceName;
        result.potWalletName = homeName;
        result.sameWallet = source == home;
        if (result.sameWallet) {
            // Inside one wallet nothing is sent anywhere, so there is nothing to charge.
            if (feeOverride && *feeOverride > 0) {
                throw Error("Setting money aside inside " + homeName + " costs nothing, so a fee cannot be added.");
            }
            result.feeSource = FeeSource::Override;
        } else {
            const Wallets wallets(db_);
            const TransferFee tf = wallets.transferFee(source, home, amount, feeOverride);
            result.fee = tf.fee;
            result.feeSource = tf.source;
        }

        // The principal leaves earned as one ordinary entry. The fee was worked out above and is passed as the
        // entry's typed fee, so the wallet's spending tariff is not applied on top of it.
        Entries entries(db_);
        const EntryId entry = entries.addOneOff(date, "Set aside: " + potName, amount, FundedFrom::Earned, source,
                                                result.fee);
        detail::insertLedger(db_, date, pot, amount, LedgerKind::SetAside,
                             "From " + sourceName + (result.sameWallet ? " (same wallet, no fee)" : ""));
        const std::int64_t ledgerId = db_.lastInsertId();

        db_.prepare("INSERT INTO set_asides(date, pot_id, source_wallet_id, amount, fee, fee_source, same_wallet, "
                    "entry_id, ledger_id) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)")
                .bind(1, date.toString()).bind(2, pot).bind(3, source).bind(4, amount).bind(5, result.fee)
                .bind(6, feeSourceName(result.feeSource)).bind(7, static_cast<std::int64_t>(result.sameWallet ? 1 : 0))
                .bind(8, entry).bind(9, ledgerId).run();
        result.id = db_.lastInsertId();

        detail::writeLog(db_, LogKind::Savings,
                         "Set aside KES " + formatMoney(amount) + " into " + potName + " from " + sourceName +
                         (result.sameWallet ? " (same wallet: no fee)"
                                            : ", fee KES " + formatMoney(result.fee) + " (" +
                                              feeSourceName(result.feeSource) + ")"));
        tx.commit();
        return result;
    }

    void Savings::undoSetAside(std::int64_t id) {
        detail::Transaction tx(db_);
        std::optional<EntryId> entry;
        {
            auto st = db_.prepare("SELECT entry_id FROM set_asides WHERE id = ?");
            st.bind(1, id);
            if (!st.step()) throw Error("No set-aside with id " + std::to_string(id) + ".");
            if (!st.isNull(0)) entry = st.integer(0);
        }
        if (entry) {
            Entries(db_).remove(*entry); // drops the ledger line and the set_asides row, and the fee line with it
        } else {
            db_.prepare("DELETE FROM set_asides WHERE id = ?").bind(1, id).run();
        }
        tx.commit();
    }

    std::vector<SetAside> Savings::setAsides(int limit) const {
        if (limit < 1) throw Error("The limit must be at least 1.");
        auto st = db_.prepare("SELECT a.id, a.date, a.pot_id, p.name, a.source_wallet_id, w.name, a.amount, a.fee, "
                              "a.fee_source, a.same_wallet FROM set_asides a JOIN pots p ON p.id = a.pot_id "
                              "JOIN pots w ON w.id = a.source_wallet_id ORDER BY a.date DESC, a.id DESC LIMIT ?");
        st.bind(1, static_cast<std::int64_t>(limit));
        std::vector<SetAside> out;
        while (st.step()) {
            SetAside a;
            a.id = st.integer(0);
            a.date = Date::parse(st.text(1));
            a.potId = st.integer(2);
            a.potName = st.text(3);
            a.sourceWalletId = st.integer(4);
            a.sourceWalletName = st.text(5);
            a.amount = st.integer(6);
            a.fee = st.integer(7);
            const std::string source = st.text(8);
            a.feeSource = source == "override" ? FeeSource::Override : source == "link" ? FeeSource::Link
                                                                                         : FeeSource::WalletTariff;
            a.sameWallet = st.integer(9) != 0;
            out.push_back(std::move(a));
        }
        return out;
    }

    Money Savings::closePot(PotId pot, const Date &date, std::optional<PotId> sweepTo) {
        detail::Transaction tx(db_);
        const std::string potName = detail::requirePot(db_, pot);
        const auto info = findPot(pot);
        if (info->isMain) throw Error("'" + potName + "' is built in and cannot be closed.");
        const PotId target = sweepTo.value_or(mainPot());
        if (target == pot) throw Error("A pot cannot be swept into itself.");
        const std::string targetName = detail::requirePot(db_, target);

        const Money left = info->balance;
        if (left != 0) {
            detail::insertLedger(db_, date, pot, -left, LedgerKind::PotSweep, "Closed: moved to " + targetName);
            detail::insertLedger(db_, date, target, left, LedgerKind::PotSweep, "From closed pot " + potName);
        }
        db_.prepare("UPDATE pots SET archived = 1 WHERE id = ?").bind(1, pot).run();
        detail::writeLog(db_, LogKind::Savings, "Closed pot " + potName + ": KES " + formatMoney(left) + " moved to " +
                                                targetName);
        tx.commit();
        return left;
    }
} // namespace pesa
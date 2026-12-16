// FTracker/core/src/entries.cpp
#include <pesa/entries.h>

#include "db.h"
#include "entry_sql.h"
#include "log_sql.h"
#include "money_sql.h"
#include "util.h"
#include "wallet_sql.h"

namespace pesa {
    namespace {
        constexpr const char *kEmptyName = "An entry name cannot be empty.";

        std::string noEntry(EntryId id) { return "No entry with id " + std::to_string(id) + "."; }

        std::string kes(Money amount) { return "KES " + formatMoney(amount); }

        struct UsableItem {
            std::string name;
            CategoryId categoryId;
            Money defaultAmount;
        };

        // Only items you could pick on the dashboard: not deleted, not paused, and the same
        // for their category.
        UsableItem loadUsableItem(detail::Database &db, ItemId id) {
            auto st = db.prepare(
                "SELECT i.name, i.category_id, i.default_amount FROM items i "
                "JOIN categories c ON c.id = i.category_id "
                "WHERE i.id = ? AND i.is_deleted = 0 AND i.is_active = 1 "
                "AND c.is_deleted = 0 AND c.is_active = 1");
            st.bind(1, id);
            if (!st.step()) {
                throw Error("Item " + std::to_string(id) + " is not available (missing, paused or deleted).");
            }
            return UsableItem{st.text(0), st.integer(1), st.integer(2)};
        }

        // The wallet an earned entry is paid from: the one you named, else the default. Money paid from
        // savings has no wallet, and naming one is a mistake worth reporting.
        std::optional<PotId> resolveWallet(detail::Database &db, FundedFrom fund, std::optional<PotId> chosen) {
            if (fund == FundedFrom::Savings) {
                if (chosen) throw Error("A wallet is for money paid from earned. Leave the wallet out, or pay it from earned.");
                return std::nullopt;
            }
            const PotId id = chosen.value_or(detail::defaultWalletId(db));
            detail::requireWallet(db, id); // throws for a savings pot or an unknown id
            return id;
        }

        void bindWallet(detail::Statement &st, int index, std::optional<PotId> wallet) {
            if (wallet) st.bind(index, *wallet);
            else st.bindNull(index);
        }

        // " (+ KES 7 fee, M-Pesa)" for the log line, or nothing.
        std::string feeNote(detail::Database &db, Money fee, std::optional<PotId> wallet) {
            if (fee <= 0 || !wallet) return "";
            return " (+ " + kes(fee) + " fee, " + detail::requireWallet(db, *wallet) + ")";
        }

        // A typed fee only makes sense for money paid from earned, and cannot be negative.
        void checkFeeOverride(FundedFrom fund, std::optional<Money> fee) {
            if (!fee) return;
            if (*fee < 0) throw Error("A fee cannot be negative.");
            if (fund == FundedFrom::Savings) throw Error("A fee is for money paid from a wallet. Leave out the fee, or pay it from earned.");
        }

        void bindFeeOverride(detail::Statement &st, int index, std::optional<Money> fee) {
            if (fee) st.bind(index, *fee);
            else st.bindNull(index);
        }

        // A fee line is made by its entry and changes with it, never by hand.
        void rejectFeeLine(const Entry &entry) {
            if (entry.feeFor) {
                throw Error("'" + entry.name + "' is a transaction fee. It follows the entry it belongs to: "
                            "change or delete that entry instead.");
            }
        }

        // The principal of a "set money aside" belongs to its set-aside: edit it through 'savings', not here.
        void rejectSetAside(detail::Database &db, const Entry &entry) {
            if (detail::isSetAside(db, entry.id)) {
                throw Error("'" + entry.name + "' is money set aside for a savings pot. Change it with 'savings', or "
                            "delete this entry to undo the whole set-aside.");
            }
        }

        // Changes where an entry is paid from and keeps the ledger (and the fee line) in step. It writes no log line:
        // each caller describes what happened in its own words (one line, not one per entry).
        void changeFund(detail::Database &db, EntryId id, FundedFrom fund) {
            // Paid from earned: the default wallet. Paid from savings: no wallet at all (NULL).
            auto update = db.prepare("UPDATE entries SET funded_from = ?, pot_id = ?, fee_override = NULL WHERE id = ?");
            update.bind(1, static_cast<std::int64_t>(fund));
            bindWallet(update, 2, fund == FundedFrom::Earned ? std::optional<PotId>(detail::defaultWalletId(db))
                                                              : std::nullopt);
            update.bind(3, id).run();
            detail::syncExpenseCover(db, id);
            detail::syncFee(db, id);
        }
    } // namespace

    EntryId Entries::addFromItem(const Date &date, ItemId itemId, std::optional<Money> amount,
                                 FundedFrom fund, std::optional<PotId> wallet,
                                 std::optional<Money> feeOverride) {
        if (amount) detail::requirePositive(*amount);
        checkFeeOverride(fund, feeOverride);

        detail::Transaction tx(db_);
        const UsableItem item = loadUsableItem(db_, itemId);
        const std::optional<PotId> pot = resolveWallet(db_, fund, wallet);
        const Money value = amount.value_or(item.defaultAmount);

        detail::ensureDay(db_, date);
        auto insert = db_.prepare("INSERT INTO entries(date, item_id, category_id, name, amount, kind, funded_from, pot_id, fee_override) "
                                  "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
        insert.bind(1, date.toString())
                .bind(2, itemId)
                .bind(3, item.categoryId)
                .bind(4, item.name)
                .bind(5, value)
                .bind(6, static_cast<std::int64_t>(EntryKind::Added))
                .bind(7, static_cast<std::int64_t>(fund));
        bindWallet(insert, 8, pot);
        bindFeeOverride(insert, 9, feeOverride);
        insert.run();
        const EntryId id = db_.lastInsertId(); // read it straight after the INSERT

        detail::syncExpenseCover(db_, id);
        const Money fee = detail::syncFee(db_, id);
        detail::recalculateDay(db_, date);
        detail::writeLog(db_, LogKind::Manual, "Added " + item.name + ": " + kes(value) + " on " + date.toString() +
                                               feeNote(db_, fee, pot));
        if (fund == FundedFrom::Savings) {
            detail::writeLog(db_, LogKind::Savings, item.name + ": " + kes(value) + " paid from Main savings");
        }
        tx.commit();
        return id;
    }

    EntryId Entries::addOneOff(const Date &date, std::string_view rawName, Money amount, FundedFrom fund,
                               std::optional<PotId> wallet, std::optional<Money> feeOverride) {
        const std::string name = detail::cleanName(rawName, kEmptyName);
        detail::requirePositive(amount);
        checkFeeOverride(fund, feeOverride);

        detail::Transaction tx(db_);
        const std::optional<PotId> pot = resolveWallet(db_, fund, wallet);
        detail::ensureDay(db_, date);
        // No item_id and no category_id: both stay NULL, which is what marks a one-off.
        auto insert = db_.prepare("INSERT INTO entries(date, name, amount, kind, funded_from, pot_id, fee_override) "
                                  "VALUES (?, ?, ?, ?, ?, ?, ?)");
        insert.bind(1, date.toString())
                .bind(2, name)
                .bind(3, amount)
                .bind(4, static_cast<std::int64_t>(EntryKind::Added))
                .bind(5, static_cast<std::int64_t>(fund));
        bindWallet(insert, 6, pot);
        bindFeeOverride(insert, 7, feeOverride);
        insert.run();
        const EntryId id = db_.lastInsertId();

        detail::syncExpenseCover(db_, id);
        const Money fee = detail::syncFee(db_, id);
        detail::recalculateDay(db_, date);
        detail::writeLog(db_, LogKind::Manual, "Added one-off " + name + ": " + kes(amount) + " on " + date.toString() +
                                               feeNote(db_, fee, pot));
        if (fund == FundedFrom::Savings) {
            detail::writeLog(db_, LogKind::Savings, name + ": " + kes(amount) + " paid from Main savings");
        }
        tx.commit();
        return id;
    }

    void Entries::setAmount(EntryId id, Money amount) {
        detail::requirePositive(amount);

        detail::Transaction tx(db_);
        const auto entry = find(id);
        if (!entry) throw Error(noEntry(id));
        rejectFeeLine(*entry);
        rejectSetAside(db_, *entry);
        if (entry->kind == EntryKind::Skipped) throw Error("A skipped entry cannot be edited.");
        if (entry->amount == amount) return; // nothing changes, so it is not "edited" (and not logged)

        if (entry->kind == EntryKind::AutoPosted) {
            // First edit of an auto entry: remember what the rule posted.
            db_.prepare("UPDATE entries SET amount = ?, original_amount = ?, kind = ? WHERE id = ?")
                    .bind(1, amount)
                    .bind(2, entry->amount)
                    .bind(3, static_cast<std::int64_t>(EntryKind::Edited))
                    .bind(4, id)
                    .run();
        } else {
            // Added stays Added. Edited stays Edited and keeps its first original amount.
            db_.prepare("UPDATE entries SET amount = ? WHERE id = ?").bind(1, amount).bind(2, id).run();
        }
        detail::syncExpenseCover(db_, id);
        detail::syncFee(db_, id); // a new amount can fall in another fee band
        detail::recalculateDay(db_, entry->date);
        detail::writeLog(db_, LogKind::Edit, "Edited " + entry->name + " (" + entry->date.toString() + "): " +
                                             formatMoney(entry->amount) + " -> " + formatMoney(amount));
        tx.commit();
    }

    void Entries::setFundedFrom(EntryId id, FundedFrom fund) {
        detail::Transaction tx(db_);
        const auto entry = find(id);
        if (!entry) throw Error(noEntry(id));
        rejectFeeLine(*entry);
        rejectSetAside(db_, *entry);
        if (entry->kind == EntryKind::Skipped) throw Error("A skipped entry cannot be edited.");
        if (entry->fund == fund) return; // already there: nothing to change or log

        // Moving where the money comes from is not an amount edit, so the kind is unchanged.
        changeFund(db_, id, fund);
        detail::writeLog(db_, LogKind::Savings,
                         entry->name + " (" + entry->date.toString() + "): " +
                         (fund == FundedFrom::Savings ? "paid from Main savings" : "moved back to earned"));
        detail::recalculateDay(db_, entry->date); // the fee line comes or goes with the funding
        tx.commit();
    }

    void Entries::setWallet(EntryId id, PotId wallet) {
        detail::Transaction tx(db_);
        const auto entry = find(id);
        if (!entry) throw Error(noEntry(id));
        rejectFeeLine(*entry);
        rejectSetAside(db_, *entry);
        if (entry->kind == EntryKind::Skipped) throw Error("A skipped entry cannot be edited.");
        if (entry->fund != FundedFrom::Earned) {
            throw Error("'" + entry->name + "' is paid from savings. Move it back to earned before choosing a wallet.");
        }
        const std::string name = detail::requireWallet(db_, wallet);
        if (entry->potId == wallet) return; // already there

        db_.prepare("UPDATE entries SET pot_id = ?, fee_override = NULL WHERE id = ?").bind(1, wallet).bind(2, id).run();
        const Money fee = detail::syncFee(db_, id);
        detail::recalculateDay(db_, entry->date);
        detail::writeLog(db_, LogKind::Edit, entry->name + " (" + entry->date.toString() + "): paid from " + name +
                                             feeNote(db_, fee, wallet));
        tx.commit();
    }

    void Entries::setFeeOverride(EntryId id, std::optional<Money> fee) {
        detail::Transaction tx(db_);
        const auto entry = find(id);
        if (!entry) throw Error(noEntry(id));
        rejectFeeLine(*entry);
        rejectSetAside(db_, *entry);
        if (entry->kind == EntryKind::Skipped) throw Error("A skipped entry cannot be edited.");
        if (entry->ruleId) throw Error("'" + entry->name + "' was posted by a rule, and rule entries are not charged a fee.");
        checkFeeOverride(entry->fund, fee);
        if (entry->fund != FundedFrom::Earned) throw Error("'" + entry->name + "' is paid from savings, so it has no fee.");

        auto update = db_.prepare("UPDATE entries SET fee_override = ? WHERE id = ?");
        bindFeeOverride(update, 1, fee);
        update.bind(2, id).run();
        const Money applied = detail::syncFee(db_, id);
        detail::recalculateDay(db_, entry->date);
        detail::writeLog(db_, LogKind::Edit, entry->name + " (" + entry->date.toString() + "): " +
                                             (fee ? "fee set to " + kes(applied) : std::string("fee back to the wallet's tariff")));
        tx.commit();
    }

    void Entries::remove(EntryId id) {
        detail::Transaction tx(db_);
        const auto entry = find(id);
        if (!entry) throw Error(noEntry(id));
        rejectFeeLine(*entry);

        detail::dropExpenseCover(db_, id); // deleting an entry paid from savings refunds the pot
        detail::dropSetAside(db_, id); // deleting a set-aside's principal undoes the set-aside
        db_.prepare("DELETE FROM entries WHERE id = ?").bind(1, id).run(); // its fee line goes with it (ON DELETE CASCADE)
        detail::recalculateDay(db_, entry->date);
        detail::writeLog(db_, LogKind::Manual, "Deleted " + entry->name + ": " + kes(entry->amount) + " on " +
                                               entry->date.toString());
        if (entry->fund == FundedFrom::Savings && entry->kind != EntryKind::Skipped) {
            detail::writeLog(db_, LogKind::Savings, kes(entry->amount) + " returned to Main savings (" +
                                                    entry->name + " deleted)");
        }
        tx.commit();
    }

    Money Entries::coverFromSavings(std::span<const EntryId> ids) {
        detail::Transaction tx(db_);
        Money total = 0;
        int covered = 0;
        for (const EntryId id: ids) {
            const auto entry = find(id);
            if (!entry) throw Error(noEntry(id));
            rejectFeeLine(*entry);
        rejectSetAside(db_, *entry);
            if (entry->kind == EntryKind::Skipped) throw Error("A skipped entry cannot be edited.");
            if (entry->fund == FundedFrom::Savings) continue; // already covered
            changeFund(db_, id, FundedFrom::Savings);
            total += entry->amount;
            ++covered;
        }
        if (covered > 0) {
            // one line for the whole action, not one per entry
            detail::writeLog(db_, LogKind::Savings, "Covered " + std::to_string(covered) +
                                                    (covered == 1 ? " entry" : " entries") + " (" + kes(total) +
                                                    ") from Main savings");
        }
        tx.commit();
        return total;
    }

    std::optional<Entry> Entries::find(EntryId id) const {
        auto st = db_.prepare(std::string(detail::kSelectEntry) + "WHERE e.id = ?");
        st.bind(1, id);
        if (!st.step()) return std::nullopt;
        return detail::readEntry(st);
    }
} // namespace pesa
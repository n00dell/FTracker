//
// Created by lee on 12/14/26.
//
// FTracker/cli/wallet_cmd.cpp
// Wallets, their tariffs, wallet-to-wallet links, transfers, and the preset file.
//
// Nothing here is asked while you record daily entries: an entry uses the default wallet and its tariff unless
// you type --wallet (and --fee). The questions below only appear when you SET UP a wallet or a tariff.
#include <cli/commands.h>

#include <cli/display.h>
#include <cli/pickers.h>
#include <cli/tariff_editor.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "pesa/tariff_presets.h"

namespace cli {
    namespace {
        // ---------------- small helpers ----------------

        std::string readFile(const std::string &path) {
            std::ifstream in(path);
            if (!in) throw pesa::Error("Could not open '" + path + "'.");
            std::stringstream all;
            all << in.rdbuf();
            return all.str();
        }

        void writeNewFile(const std::string &path, const std::string &text, bool overwrite) {
            if (!overwrite && std::ifstream(path).good()) {
                throw pesa::Error("'" + path + "' already exists. Delete it, or add --yes to replace it.");
            }
            std::ofstream out(path, std::ios::trunc);
            if (!out) throw pesa::Error("Could not write '" + path + "'.");
            out << text;
        }

        // "M-Pesa" -> "M-Pesa", "My Bank" -> "My_Bank": safe to use in a file name.
        std::string fileSafe(const std::string &name) {
            std::string out;
            for (const char c: name) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
            return out;
        }

        // "name" inside the folder given with --dir (or the current folder).
        std::string inDir(const std::optional<std::string> &dir, const std::string &name) {
            if (!dir || dir->empty()) return name;
            return dir->back() == '/' ? *dir + name : *dir + "/" + name;
        }

        void printSchedule(Console &io, const pesa::FeeSchedule &fee) {
            io.out() << "  " << fee.describe() << "\n";
            printFeeTiers(io, fee);
        }

        pesa::TariffPreset requirePreset(Context &ctx, const std::string &name) {
            if (const auto preset = ctx.app.tariffPresets().find(name)) return *preset;
            throw pesa::Error("No preset called '" + name + "'. See 'wallet preset list'.");
        }

        // The wallet typed after the command, or a numbered list.
        pesa::PotId walletArg(Context &ctx, ArgReader &reader, const std::string &label) {
            if (const auto text = reader.next()) return walletRef(ctx, *text);
            return pickWallet(ctx, label);
        }

        // Preview, then: Enter/a accept, u update, c/q cancel. Returns the tariff to save, or nothing if cancelled.
        // `assumeYes` (--yes) skips the questions, for scripts.
        std::optional<pesa::FeeSchedule> review(Context &ctx, const std::string &heading, pesa::FeeSchedule fee,
                                                bool assumeYes) {
            auto &io = ctx.io;
            while (true) {
                io.out() << "\n" << heading << "\n";
                printSchedule(io, fee);
                if (assumeYes) return fee;
                io.out() << "\n";
                const std::string answer = toLower(io.askText("Accept (Enter or a), update the bands (u), cancel (c or q)", "a"));
                if (answer == "a" || answer == "accept") return fee;
                if (answer == "c" || answer == "cancel") return std::nullopt;
                if (answer != "u" && answer != "update") {
                    io.out() << "  Please answer a, u or c.\n";
                    continue;
                }
                try {
                    const auto how = io.askChoice("Update how", {"Edit the bands here, with the arrow keys",
                                                                 "Import the bands from a CSV file", "Go back"}, 0);
                    if (how == 0) {
                        if (fee.kind() == pesa::FeeKind::Percent) {
                            io.out() << "  Note: a percentage fee cannot be shown as bands. Saving replaces it.\n";
                        }
                        if (const auto edited = editTariff(io, heading, startingBands(fee))) fee = pesa::FeeSchedule::tiered(*edited);
                    } else if (how == 1) {
                        fee = pesa::parseTariffCsv(readFile(io.askText("CSV file (min_amount,max_amount,fee)")));
                    }
                } catch (const GoBack &) {
                    // back to the accept / update question
                } catch (const pesa::Error &e) {
                    io.out() << "  " << e.what() << "\n"; // a bad CSV: nothing changed, ask again
                }
            }
        }

        // --preset / --csv / --flat / --percent: the tariff these options describe, if any.
        std::optional<std::pair<std::string, pesa::FeeSchedule> > scheduleFromFlags(Context &ctx, Args &args) {
            const auto preset = takeOption(args, "--preset");
            const auto csv = takeOption(args, "--csv");
            const auto flat = takeOption(args, "--flat");
            const auto percent = takeOption(args, "--percent");
            const int asked = (preset ? 1 : 0) + (csv ? 1 : 0) + (flat ? 1 : 0) + (percent ? 1 : 0);
            if (asked > 1) throw pesa::Error("Choose one of --preset, --csv, --flat or --percent.");
            if (preset) return std::pair{"Preset '" + requirePreset(ctx, *preset).name + "'", requirePreset(ctx, *preset).fee};
            if (csv) return std::pair{"Bands from " + *csv, pesa::parseTariffCsv(readFile(*csv))};
            if (flat) return std::pair{std::string("A flat fee"), pesa::FeeSchedule::flat(parseAmount(*flat))};
            if (percent) return std::pair{std::string("A percentage fee"), pesa::FeeSchedule::percent(parsePercentBasisPoints(*percent))};
            return std::nullopt;
        }

        // Which preset? A numbered list. `extra` adds choices after the presets.
        std::size_t askPreset(Context &ctx, const std::string &label, const std::vector<pesa::TariffPreset> &presets,
                              const std::vector<std::string> &before, const std::vector<std::string> &after) {
            std::vector<std::string> options = before;
            for (const auto &p: presets) {
                options.push_back(p.name + (p.type.empty() ? "" : "  (" + p.type + ")") + "  " + p.fee.describe());
            }
            options.insert(options.end(), after.begin(), after.end());
            return ctx.io.askChoice(label, options, 0);
        }

        // ---------------- tables ----------------

        void printWalletTable(Console &io, const std::vector<pesa::Wallet> &wallets) {
            Table table({{"ID", Table::Align::Right}, {"Wallet"}, {"Type"}, {"Default"}, {"Tariff", Table::Align::Left, 48},
                         {"Balance", Table::Align::Right}});
            pesa::Money total = 0;
            for (const pesa::Wallet &w: wallets) {
                table.addRow({std::to_string(w.id), w.name, pesa::walletTypeName(w.type), w.isDefault ? "yes" : "",
                              w.fee.describe(), formatMoney(w.balance)}, w.balance < 0 ? Style::Red : Style::Normal);
                total += w.balance;
            }
            table.print(io);
            io.out() << "  Total earned " << formatMoney(total) << "\n";
        }

        void printLinks(Console &io, const std::vector<pesa::WalletLink> &links) {
            if (links.empty()) {
                io.out() << "  No transfer tariffs. A transfer then costs what the sending wallet's own tariff says.\n"
                            "  Try: wallet link <from> <to>\n";
                return;
            }
            Table table({{"From"}, {"To"}, {"Transfer tariff", Table::Align::Left, 52}});
            for (const auto &l: links) table.addRow({l.fromName, l.toName, l.fee.describe()});
            table.print(io);
        }

        void printTransfers(Console &io, const std::vector<pesa::Transfer> &transfers) {
            if (transfers.empty()) {
                io.out() << "  No transfers yet. Try: wallet transfer 5,000 --from Equity --to M-Pesa\n";
                return;
            }
            Table table({{"ID", Table::Align::Right}, {"Date"}, {"From"}, {"To"}, {"Amount", Table::Align::Right},
                         {"Fee", Table::Align::Right}, {"Fee from"}});
            for (const auto &t: transfers) {
                table.addRow({std::to_string(t.id), t.date.toString(), t.fromName, t.toName, formatMoney(t.amount),
                              formatMoney(t.fee), pesa::feeSourceName(t.feeSource)});
            }
            table.print(io);
        }

        void printPresetList(Console &io, const std::vector<pesa::TariffPreset> &presets) {
            if (presets.empty()) {
                io.out() << "  No presets. Try: wallet preset new <name>\n";
                return;
            }
            Table table({{"Preset"}, {"Type"}, {"Bands", Table::Align::Right}, {"Fees", Table::Align::Left, 40}});
            for (const auto &p: presets) {
                table.addRow({p.name, p.type, std::to_string(p.fee.tiers().size()), p.fee.describe()});
            }
            table.print(io);
        }

        // ---------------- sub-commands ----------------

        int addWallet(Context &ctx, Args &rest, ArgReader &reader, bool assumeYes) {
            auto &io = ctx.io;
            const bool makeDefault = takeFlag(rest, "--default");
            const auto typeText = takeOption(rest, "--type");
            const auto presetText = takeOption(rest, "--preset");
            const auto typed = reader.rest();

            std::string name = typed ? *typed : std::string();
            std::optional<pesa::WalletType> type;
            if (typeText) {
                type = pesa::parseWalletType(*typeText);
                if (!type) throw pesa::Error("The type is cash, bank, mobile, digital or other.");
            }
            const auto presets = ctx.app.tariffPresets().list();

            // 0 = no preset, 1 = a preset from the file, 2 = my own bands
            int tariffChoice = 0;
            std::optional<pesa::TariffPreset> preset;
            if (presetText) {
                if (toLower(*presetText) != "none") {
                    tariffChoice = 1;
                    preset = requirePreset(ctx, *presetText);
                }
            }

            std::vector<Step> steps;
            if (!typed) steps.push_back({[&] { name = io.askText("Wallet name", name.empty() ? std::nullopt : std::optional(name)); }});
            if (!typed && !type) {
                steps.push_back({[&] {
                    const auto pick = io.askChoice("What kind of wallet is it", {"Cash", "Bank", "Mobile Money", "Digital", "Other"}, 4);
                    type = static_cast<pesa::WalletType>(pick);
                }});
            }
            if (!typed && !presetText) {
                steps.push_back({[&] {
                    const auto pick = askPreset(ctx, "Does it charge a fee when you pay from it", presets,
                                                {"No fee"}, {"Custom: enter my own bands"});
                    if (pick == 0) { tariffChoice = 0; preset.reset(); }
                    else if (pick <= presets.size()) { tariffChoice = 1; preset = presets[pick - 1]; }
                    else { tariffChoice = 2; preset.reset(); }
                }});
            }
            runSteps(steps);

            pesa::FeeSchedule fee;
            if (tariffChoice == 1) {
                const auto reviewed = review(ctx, "Preset '" + preset->name + "' for " + name, preset->fee, assumeYes);
                if (!reviewed) throw Cancelled{};
                fee = *reviewed;
            } else if (tariffChoice == 2) {
                const auto bands = editTariff(io, "Bands for " + name, {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}});
                if (!bands) throw Cancelled{};
                fee = pesa::FeeSchedule::tiered(*bands);
            }

            const auto id = ctx.app.wallets().add(name, fee, makeDefault, type.value_or(pesa::WalletType::Other));
            ctx.focus.newWallet = id;
            io.out() << "\nAdded wallet '" << name << "' (#" << id << ").\n\n";
            printWalletTable(io, ctx.app.wallets().list(pesa::Date::today()));
            return 0;
        }

        int tariffCommand(Context &ctx, Args &rest, bool assumeYes) {
            auto &io = ctx.io;
            auto &wallets = ctx.app.wallets();
            const pesa::Date today = pesa::Date::today();

            static const std::vector<std::string> actions{"show", "edit", "set", "export", "import"};
            std::string action = "show";
            std::size_t from = 2;
            if (rest.size() >= 3 && std::ranges::find(actions, toLower(rest[2])) != actions.end()) {
                action = toLower(rest[2]);
                from = 3;
            }
            const auto fileOption = takeOption(rest, "--file");
            const auto dirOption = takeOption(rest, "--dir");
            const auto flagged = (action == "set") ? scheduleFromFlags(ctx, rest) : std::nullopt;
            const bool clear = (action == "set") && takeFlag(rest, "--clear");
            ArgReader reader(rest, from);
            const auto id = walletArg(ctx, reader, "Which wallet's tariff");
            const auto wallet = *wallets.find(id, today);

            if (action == "show") {
                io.out() << wallet.name << ":\n";
                printSchedule(io, wallet.fee);
                return 0;
            }
            if (action == "export") {
                const std::string path = fileOption.value_or(inDir(dirOption, fileSafe(wallet.name) + "_tariff.csv"));
                writeNewFile(path, pesa::tariffToCsv(wallet.fee), assumeYes);
                io.out() << "Wrote " << path << ".\n";
                return 0;
            }
            if (action == "edit") {
                if (wallet.fee.kind() == pesa::FeeKind::Percent) {
                    io.out() << "Note: " << wallet.name << " charges a percentage, which cannot be shown as bands. Saving replaces it.\n";
                }
                const auto bands = editTariff(io, "Tariff for " + wallet.name, startingBands(wallet.fee));
                if (!bands) {
                    io.out() << "Nothing was changed.\n";
                    return 0;
                }
                wallets.setFee(id, pesa::FeeSchedule::tiered(*bands));
                io.out() << "Saved. It applies to payments you record from now on; fees already posted stay as they were.\n";
                printSchedule(io, wallets.find(id, today)->fee);
                return 0;
            }
            // set / import
            std::optional<std::pair<std::string, pesa::FeeSchedule> > chosen = flagged;
            if (action == "import") {
                const auto file = reader.next();
                chosen = std::pair{std::string("Bands from ") + (file ? *file : ""),
                                   pesa::parseTariffCsv(readFile(file ? *file : io.askText("CSV file (min_amount,max_amount,fee)")))};
            }
            if (clear) {
                wallets.setFee(id, pesa::FeeSchedule::none());
                io.out() << wallet.name << " now has no fees.\n";
                return 0;
            }
            if (!chosen) throw pesa::Error("Say what to set: --preset <name>, --csv <file>, --flat <amt>, --percent <pct> or --clear. "
                                           "Or use 'wallet tariff edit'.");
            const auto reviewed = review(ctx, chosen->first + " for " + wallet.name, chosen->second, assumeYes);
            if (!reviewed) {
                io.out() << "Nothing was changed.\n";
                return 0;
            }
            wallets.setFee(id, *reviewed);
            io.out() << "Saved. It applies to payments you record from now on; fees already posted stay as they were.\n";
            return 0;
        }

        int linkCommand(Context &ctx, Args &rest, bool assumeYes) {
            auto &io = ctx.io;
            auto &wallets = ctx.app.wallets();
            const pesa::Date today = pesa::Date::today();

            const bool remove = takeFlag(rest, "--remove");
            const bool templateOnly = takeFlag(rest, "--template");
            const bool edit = takeFlag(rest, "--edit");
            const auto dirOption = takeOption(rest, "--dir");
            const auto flagged = scheduleFromFlags(ctx, rest);
            ArgReader reader(rest, 2);

            const auto from = walletArg(ctx, reader, "Transfers FROM which wallet");
            pesa::PotId to = 0;
            if (const auto text = reader.next()) {
                to = walletRef(ctx, *text);
            } else {
                // Pick the destination from the wallets that exist, so the link is stored by wallet id.
                std::vector<pesa::Wallet> others;
                for (auto &w: wallets.list(today)) if (w.id != from) others.push_back(std::move(w));
                if (others.empty()) throw pesa::Error("There is no other wallet to link to. Add one with 'wallet add'.");
                std::vector<std::string> names;
                for (const auto &w: others) names.push_back(w.name);
                to = others[io.askChoice("Transfers TO which wallet", names)].id;
            }
            if (from == to) throw pesa::Error("Pick two different wallets.");
            const std::string fromName = wallets.find(from, today)->name;
            const std::string toName = wallets.find(to, today)->name;
            const std::string heading = "Transfer tariff " + fromName + " to " + toName;
            const auto existing = wallets.findLink(from, to);

            if (remove) {
                wallets.removeLink(from, to);
                io.out() << "Removed. Transfers from " << fromName << " to " << toName << " now cost what " << fromName
                         << "'s own tariff says.\n";
                return 0;
            }

            std::optional<pesa::FeeSchedule> fee;
            std::string label = heading;
            if (templateOnly) {
                const std::string path = inDir(dirOption, fileSafe(fromName) + "_to_" + fileSafe(toName) + "_template.csv");
                writeNewFile(path, pesa::tariffCsvTemplate(), assumeYes);
                io.out() << "Wrote " << path << ". Fill in the fees, then run:\n  wallet link " << fromName << " " << toName
                         << " --csv " << path << "\n";
                return 0;
            }
            if (flagged) {
                fee = flagged->second;
                label = flagged->first + ": " + heading;
            } else if (edit) {
                const auto bands = editTariff(io, heading, startingBands(existing ? existing->fee : pesa::FeeSchedule{}));
                if (!bands) { io.out() << "Nothing was changed.\n"; return 0; }
                fee = pesa::FeeSchedule::tiered(*bands);
            } else {
                // Guided: how do you want to set it?
                const auto how = io.askChoice("How do you want to set the tariff for " + fromName + " to " + toName,
                                              {"Use a preset", "Enter the bands here, with the arrow keys",
                                               "Generate a CSV template to fill in", "Import a CSV file",
                                               "Make it free", "Remove this link"}, 0);
                if (how == 0) {
                    const auto presets = ctx.app.tariffPresets().list();
                    if (presets.empty()) throw pesa::Error("There are no presets. Add one with 'wallet preset new <name>'.");
                    const auto pick = askPreset(ctx, "Which preset", presets, {}, {});
                    fee = presets[pick].fee;
                    label = "Preset '" + presets[pick].name + "': " + heading;
                } else if (how == 1) {
                    const auto bands = editTariff(io, heading, startingBands(existing ? existing->fee : pesa::FeeSchedule{}));
                    if (!bands) { io.out() << "Nothing was changed.\n"; return 0; }
                    fee = pesa::FeeSchedule::tiered(*bands);
                } else if (how == 2) {
                    const std::string path = inDir(dirOption, fileSafe(fromName) + "_to_" + fileSafe(toName) + "_template.csv");
                    writeNewFile(path, pesa::tariffCsvTemplate(), assumeYes);
                    io.out() << "Wrote " << path << ". Fill in the fees, then run:\n  wallet link " << fromName << " " << toName
                             << " --csv " << path << "\n";
                    return 0;
                } else if (how == 3) {
                    const std::string file = io.askText("CSV file (min_amount,max_amount,fee)");
                    fee = pesa::parseTariffCsv(readFile(file));
                    label = "Bands from " + file + ": " + heading;
                } else if (how == 4) {
                    fee = pesa::FeeSchedule::none();
                } else {
                    wallets.removeLink(from, to);
                    io.out() << "Removed.\n";
                    return 0;
                }
            }

            const auto reviewed = review(ctx, label, *fee, assumeYes);
            if (!reviewed) {
                io.out() << "Nothing was changed.\n";
                return 0;
            }
            wallets.setLink(from, to, *reviewed);
            io.out() << "Saved. Transfers from " << fromName << " to " << toName << " now use this tariff.\n";
            return 0;
        }

        int transferCommand(Context &ctx, Args &rest) {
            auto &io = ctx.io;
            auto &wallets = ctx.app.wallets();
            const pesa::Date today = pesa::Date::today();

            const auto fromText = takeOption(rest, "--from");
            const auto toText = takeOption(rest, "--to");
            const auto dateText = takeOption(rest, "--date");
            const auto feeText = takeOption(rest, "--fee");
            ArgReader reader(rest, 2);
            const auto amountText = reader.next();

            pesa::Money amount = 0;
            pesa::PotId from = 0, to = 0;
            pesa::Date date = dateText ? parseDate(*dateText) : today;
            std::vector<Step> steps;
            if (!amountText) steps.push_back({[&] { amount = io.askAmount("Amount to move (KES)"); }});
            if (!fromText) steps.push_back({[&] { from = pickWallet(ctx, "Move it FROM which wallet"); }});
            if (!toText) steps.push_back({[&] { to = pickWallet(ctx, "Move it TO which wallet"); }});
            runSteps(steps);
            if (amountText) amount = parseAmount(*amountText);
            if (fromText) from = walletRef(ctx, *fromText);
            if (toText) to = walletRef(ctx, *toText);

            std::optional<pesa::Money> feeOverride;
            if (feeText) feeOverride = parseAmount(*feeText);

            const auto done = wallets.transfer(date, from, to, amount, feeOverride);
            io.out() << "Moved KES " << formatMoney(done.amount) << " from " << done.fromName << " to " << done.toName << ".\n";
            if (done.fee > 0) {
                const char *why = done.feeSource == pesa::FeeSource::Override ? "the fee you typed"
                                  : done.feeSource == pesa::FeeSource::Link ? "the transfer tariff between these wallets"
                                                                            : "the sending wallet's own tariff";
                io.out() << "  Fee KES " << formatMoney(done.fee) << ", from " << why << ". It is posted as an expense on "
                         << done.date.toString() << ".\n";
            } else {
                io.out() << "  No fee.\n";
            }
            autoCoverAfterChange(ctx);
            return 0;
        }

        int presetCommand(Context &ctx, Args &rest, bool assumeYes) {
            auto &io = ctx.io;
            auto &presets = ctx.app.tariffPresets();
            const auto typeText = takeOption(rest, "--type");
            const std::string sub = rest.size() >= 3
                                        ? toLower(rest[2])
                                        : chooseSubcommand(io, "Tariff presets", {{"List the presets", "list"}, {"Show one", "show"},
                                                                                  {"Edit one (arrow keys)", "edit"}, {"Create a new one", "new"},
                                                                                  {"Import one from a CSV file", "import"}, {"Delete one", "delete"}});
            ArgReader reader(rest, 3);

            const auto presetArg = [&](const std::string &label) {
                if (const auto text = reader.next()) return requirePreset(ctx, *text);
                const auto all = presets.list();
                if (all.empty()) throw pesa::Error("There are no presets. Try: wallet preset new <name>");
                return all[askPreset(ctx, label, all, {}, {})];
            };
            const auto typeFor = [&](const std::string &fallback) -> std::string {
                if (typeText) {
                    const auto t = pesa::parseWalletType(*typeText);
                    if (!t) throw pesa::Error("The type is cash, bank, mobile, digital or other.");
                    return pesa::walletTypeName(*t);
                }
                if (assumeYes) return fallback;
                return pesa::walletTypeName(static_cast<pesa::WalletType>(
                    io.askChoice("What kind of wallet is it for", {"Cash", "Bank", "Mobile Money", "Digital", "Other"}, 4)));
            };

            if (sub == "list") {
                printPresetList(io, presets.list());
                io.out() << "  The presets live in " << (presets.file().empty() ? std::string("memory (no file)") : presets.file().string())
                         << ". Edit the file by hand, or use 'wallet preset edit <name>'.\n";
                return 0;
            }
            if (sub == "show") {
                const auto p = presetArg("Show which preset");
                io.out() << p.name << (p.type.empty() ? "" : " (" + p.type + ")") << ":\n";
                printSchedule(io, p.fee);
                return 0;
            }
            if (sub == "edit") {
                auto p = presetArg("Edit which preset");
                const auto bands = editTariff(io, "Preset " + p.name, startingBands(p.fee));
                if (!bands) { io.out() << "Nothing was changed.\n"; return 0; }
                p.fee = pesa::FeeSchedule::tiered(*bands);
                presets.set(p);
                io.out() << "Saved '" << p.name << "' in " << presets.file().string() << ".\n";
                return 0;
            }
            if (sub == "new") {
                const auto name = reader.rest();
                const std::string title = name ? *name : io.askText("Name of the new preset");
                if (presets.find(title)) throw pesa::Error("A preset called '" + title + "' already exists. Use 'wallet preset edit'.");
                const std::string type = typeFor("Other");
                const auto bands = editTariff(io, "New preset " + title, {pesa::FeeTier{.from = 0, .to = std::nullopt, .fee = 0}});
                if (!bands) { io.out() << "Nothing was saved.\n"; return 0; }
                presets.set({title, type, pesa::FeeSchedule::tiered(*bands)});
                io.out() << "Saved '" << title << "'.\n";
                return 0;
            }
            if (sub == "import") {
                const auto name = reader.next();
                const auto file = reader.next();
                const std::string title = name ? *name : io.askText("Preset name");
                const auto fee = pesa::parseTariffCsv(readFile(file ? *file : io.askText("CSV file (min_amount,max_amount,fee)")));
                const auto existing = presets.find(title);
                const std::string type = existing ? existing->type : typeFor("Other");
                const auto reviewed = review(ctx, "Preset '" + title + "'", fee, assumeYes);
                if (!reviewed) { io.out() << "Nothing was saved.\n"; return 0; }
                presets.set({existing ? existing->name : title, type, *reviewed});
                io.out() << "Saved.\n";
                return 0;
            }
            if (sub == "delete") {
                const auto p = presetArg("Delete which preset");
                if (!assumeYes && !io.askYesNo("Delete the preset '" + p.name + "'? Wallets that used it keep their tariff.", false)) {
                    io.out() << "Kept it.\n";
                    return 0;
                }
                presets.remove(p.name);
                io.out() << "Deleted.\n";
                return 0;
            }
            printUsage(io);
            return 2;
        }
    } // namespace

    int runWallet(Context &ctx, const Args &args) {
        auto &io = ctx.io;
        auto &wallets = ctx.app.wallets();
        const pesa::Date today = pesa::Date::today();

        Args rest = args;
        const bool yes = takeFlag(rest, "--yes");
        const std::string sub = rest.size() >= 2
                                    ? rest[1]
                                    : chooseSubcommand(io, "Wallets", {{"List wallets", "list"}, {"Add a wallet", "add"},
                                                                       {"Change a wallet's tariff", "tariff"},
                                                                       {"Set the tariff between two wallets", "link"},
                                                                       {"See the transfer tariffs", "links"},
                                                                       {"Move money between wallets", "transfer"},
                                                                       {"See the transfers", "transfers"},
                                                                       {"Tariff presets", "preset"}});
        Args work = rest;
        if (rest.size() < 2) work.insert(work.begin() + 1, sub); // so the handlers see the word that was chosen
        ArgReader reader(work, 2);

        if (sub == "manage") {
            const std::string what = chooseSubcommand(io, "Wallet setup", {{"Add a wallet", "add"}, {"Set the default", "default"},
                                                                           {"Edit a tariff", "edit"}, {"Show a tariff", "show"}});
            if (what == "edit" || what == "show") return runWallet(ctx, {"wallet", "tariff", what});
            return runWallet(ctx, {"wallet", what});
        }
        if (sub == "move") {
            const std::string what = chooseSubcommand(io, "Between wallets", {{"Move money", "transfer"}, {"Set a pair's tariff", "link"},
                                                                              {"See transfers", "transfers"}, {"See pair tariffs", "links"}});
            return runWallet(ctx, {"wallet", what});
        }
        if (sub == "list") {
            printWalletTable(io, wallets.list(today));
            return 0;
        }
        if (sub == "add") return addWallet(ctx, work, reader, yes);
        if (sub == "default") {
            const auto id = walletArg(ctx, reader, "Which wallet is the default");
            wallets.setDefault(id);
            io.out() << "Entries, income and \"I got paid\" now use " << wallets.find(id, today)->name
                     << " unless you name another wallet.\n";
            return 0;
        }
        if (sub == "type") {
            const auto id = walletArg(ctx, reader, "Change the type of which wallet");
            const auto text = reader.next();
            const auto type = text ? pesa::parseWalletType(*text)
                                   : std::optional(static_cast<pesa::WalletType>(io.askChoice(
                                         "What kind of wallet is it", {"Cash", "Bank", "Mobile Money", "Digital", "Other"}, 4)));
            if (!type) throw pesa::Error("The type is cash, bank, mobile, digital or other.");
            wallets.setType(id, *type);
            io.out() << "Done.\n";
            return 0;
        }
        if (sub == "tariff") return tariffCommand(ctx, work, yes);
        if (sub == "link") return linkCommand(ctx, work, yes);
        if (sub == "links") {
            printLinks(io, wallets.links());
            return 0;
        }
        if (sub == "transfer") return transferCommand(ctx, work);
        if (sub == "transfers") {
            printTransfers(io, wallets.transfers());
            return 0;
        }
        if (sub == "untransfer") {
            const auto text = reader.next();
            const auto id = text ? parseId(*text, "transfer") : parseId(io.askText("Transfer id (see 'wallet transfers')"), "transfer");
            wallets.removeTransfer(id);
            io.out() << "Undone. The fee entry, if any, is gone too.\n";
            return 0;
        }
        if (sub == "preset") return presetCommand(ctx, work, yes);

        printUsage(io);
        return 2;
    }
} // namespace cli
// FTracker/cli/dispatch.cpp
#include <cli/commands.h>

namespace cli {
    void printUsage(Console &io) {
        io.out() <<
                "Pesa command line\n\n"
                "Run pesa-cli with no arguments for the interactive shell. Leave arguments out of\n"
                "any command and Pesa asks for them step by step (Enter on a blank question cancels).\n\n"
                "Catalog  (categories and the items inside them)\n"
                "  catalog [--all]                        show everything\n"
                "  catalog add                            add a category or an item, step by step\n"
                "  catalog edit                           pick something, then change it\n\n"
                "Categories\n"
                "  category add <name> [--budget <amount> [--threshold <pct>]]\n"
                "  category list [--all | --deleted]      with budgets: spent / budget, threshold and status\n"
                "  category budget <id> <amount> [--threshold <pct>]   budget per pay period; threshold default 80 (80, 80% or 0.8)\n"
                "  category budget <id> --threshold <pct>              change only the threshold\n"
                "  category unbudget <id>                 remove the budget\n"
                "  category rename <id> <new name>\n"
                "  category deactivate <id>               pause it (name stays reserved)\n"
                "  category activate <id>\n"
                "  category delete <id>                   soft delete (name becomes free)\n"
                "  category restore <id>                  undo a delete\n\n"
                "Items  (<category> is an id or a name; the built-in category Misc holds the leftovers)\n"
                "  item add <category> <amount> <name>\n"
                "  item list [<category>] [--all | --deleted]\n"
                "  item rename <id> <new name>\n"
                "  item amount <id> <amount>\n"
                "  item deactivate <id> | activate <id> | delete <id> | restore <id>\n\n"
                "Rules  (WHEN items post; the items say what and how much)\n"
                "  rule add <name> --days mon,tue,.. | daily | weekdays | weekend  [--monthly <day 1-31>]\n"
                "           [--item <id>... | --items 1,2,3 | --category <name|id> [--exclude <id>...]] [--from <date>] [--to <date>]\n"
                "                                         --category makes the rule FOLLOW that category: items added to it later join in\n"
                "  rule list [--all | --deleted]\n"
                "  rule preview <id> [<days>]             the dates it will post in the next days (default 30)\n"
                "  rule rename <id> <new name>\n"
                "  rule additem <id> <item-id>... | rule removeitem <id> <item-id>...   (rules that list their own items)\n"
                "  rule exclude <id> <item-id>... | rule include <id> <item-id>...      (rules that follow a category)\n"
                "  rule end <id> <last-day>               a change = end the old rule, add a new one\n"
                "  rule deactivate <id> | activate <id> | delete <id> | restore <id>\n\n"
                "Skips, wipe and restore  (these can reach back into days already posted; each shows a preview first)\n"
                "  rule adjust <change> <name> --item <id>... --from <date> [--to <date>]   a price change (10 or -10)\n"
                "  skip add <name> --from <date> [--to <date>] [--category <name|id>]... [--item <id>]...\n"
                "  skip list | skip remove [<id>]\n"
                "  wipe <first-day> <last-day>            delete rule-posted entries you never touched (past days only)\n"
                "  restore                                list restore points\n"
                "  restore <id>                           go back to one\n"
                "  (add --yes to any of these to skip the question)\n\n"
                "Money  (periods, income, savings)\n"
                "  status [--horizon day|week|period]     where you stand, and what is safe to spend (per day, week or period)\n"
                "  paid [--date <d>] [--amount <n>] [--next <d>] [--pot <pot>] [--wallet <wallet>]\n"
                "                                         I got paid: closes the period, the leftover goes to savings\n"
                "                                         --date can be any day after the current period began (default: today); income and\n"
                "                                         entries dated from then on go to the new period\n"
                "  paid --undo                            reverse the latest \"I got paid\" (shows what changes first)\n"
                "  period list                            the open period and the closed ones, with ids\n"
                "  period move <id> --start <date> [--yes]   pay really arrived on another day: move the open period's start\n"
                "                                         (shows what changes first; the earlier period's leftover is corrected)\n"
                "  delay [<days> | <date>]                my pay is late: move the expected payday\n"
                "  income add <amount> <label>            money that arrived (a gift, a project payment)\n"
                "  income list\n"
                "  savings                                pots and balances\n"
                "  savings ledger                         every movement\n"
                "  savings add <amount> [--pot <pot>] [<note>]\n"
                "  savings move <amount> [--pot <pot>]    move savings into earned money\n"
                "  savings cover <entry-id>...            pay those entries from savings\n"
                "  savings newpot <name> [--locked | --tied] [--wallet <wallet>]   a pot lives in a wallet (default: the default wallet)\n"
                "  savings add <amount> --from <wallet> [--pot <pot>] [--fee <n>]   set money aside (same as 'savings aside')\n"
                "  savings aside <amount> [--pot <pot>] [--from <wallet>] [--fee <n>]\n"
                "                                         takes money out of earned and puts it in a pot. From the pot's own wallet it is\n"
                "                                         only earmarked: no fee. From another wallet it costs that move's tariff, once\n"
                "  savings asides | savings unaside <id>  what was set aside, and undo one\n"
                "  savings pot                            new or close a pot (used by the menu)\n"
                "  savings close [<pot>]                  move what is left to Main savings and close the pot (history kept)\n"
                "  savings [--all]                        --all also lists closed pots\n\n"
                "Pots and wallets  (earned money lives in wallets such as M-Pesa, Cash, Bank; savings pots are separate)\n"
                "  pot list                               wallets with their balances and fees, then the savings pots\n"
                "  pot add <name> [--default] [--preset mpesa | --flat <amt> | --percent <pct> | --tier <from>-<to>:<fee>...]\n"
                "  pot add <name> --savings [--locked | --tied]    a savings pot (same as 'savings newpot')\n"
                "  pot default <wallet>                   the wallet used when you do not name one\n"
                "  pot fee <wallet>                       show its fee\n"
                "  pot fee <wallet> --preset mpesa        Safaricom send-money tariff: free to 100, then 7, 13, 23 ... 108\n"
                "  pot fee <wallet> --tier 0-100:0 --tier 101-500:7 --tier 501-:13    your own bands (the last may be open: 501-)\n"
                "  pot fee <wallet> --flat <amt> | --percent <pct> | --clear\n"
                "                                         a fee is added as its own \"Fee: ...\" entry whenever you record a payment\n"
                "                                         from that wallet. Entries a rule posts are not charged a fee.\n\n"
                "Wallets, tariffs and transfers (nothing here is asked while you record daily entries)\n"
                "  wallet list | wallet add [<name>] [--type cash|bank|mobile|digital|other] [--preset <name>|none] [--default] [--yes]\n"
                "                                         guided add shows the preset's table first: Enter accepts, u updates, c cancels\n"
                "  wallet default <wallet> | wallet type <wallet> <type>\n"
                "  wallet tariff [show] <wallet> | wallet tariff edit <wallet>     edit the bands with the arrow keys\n"
                "  wallet tariff set <wallet> --preset <name> | --csv <file> | --flat <amt> | --percent <pct> | --clear [--yes]\n"
                "  wallet tariff export <wallet> [--dir <folder>] | wallet tariff import <wallet> <file>\n"
                "  wallet link <from> [<to>] [--preset <name> | --csv <file> | --flat <amt> | --percent <pct> | --edit | --template | --remove]\n"
                "                                         [--dir <folder>] [--yes] the tariff for sending from one wallet to another\n"
                "                                         (--template writes <from>to<to>_template.csv to fill in)\n"
                "  wallet links\n"
                "  wallet transfer <amount> --from <w1> --to <w2> [--date <d>] [--fee <n>]\n"
                "                                         fee: your --fee, else the link, else <w1>'s tariff\n"
                "  wallet manage | wallet move            guided: add / default / tariff, and links / transfers (used by the menu)\n"
                "  wallet transfers | wallet untransfer <id>\n"
                "  wallet preset list | show <name> | edit <name> | new <name> [--type <t>] | import <name> <file> | delete <name>\n"
                "                                         presets live in tariff_presets.csv next to the database: edit it by hand any time\n\n"
                "Goals and funds\n"
                "  goal add <price> <name> [--priority <n>] [--date <d>] [--savings | --earned] [--gift] [--auto] [--estimate]\n"
                "  goal list [--bought]                   what you still want to buy, in priority order (lower first)\n"
                "  goal edit <id> [--name <n>] [--amount <n>] [--estimate | --exact] [--priority <n>] [--date <d> | --nodate]\n"
                "                 [--savings | --earned] [--gift | --nogift] [--auto | --noauto]\n"
                "  goal buy <id> [--how savings|move|earned] [--pot <pot>] [--price <actual>]\n"
                "  goal delete <id>\n"
                "  goal due                               goals whose date has come\n"
                "  goal add ... --pot <pot> --expiry <date>   a goal can live in a pot and have a deadline (edit: --pot, --nopot,\n"
                "                                         --expiry, --noexpiry). A pot's money goes to its goals by priority, then expiry\n"
                "  goal fund <id> [<amount>] [--from <wallet>]   set money aside into the goal's pot\n"
                "  goal manage [<id>]                     pick a goal, then edit, fund, buy or delete it (used by the menu)\n"
                "  goal waterfall [<pot>]                 who gets what in each goal pot, with urgency and missed-deadline warnings\n"
                "  goal buy <id> [--keep-open] [--yes]    the last goal of a pot sweeps the leftover to Main savings and closes the pot\n"
                "  fund add <target> <name> [--pot <pot>] [--date <date>]   a target you save towards, tracked against a pot\n"
                "  fund date <id> <date|none>             set or clear the fund's target date\n"
                "  fund list\n"
                "  fund delete <id>\n\n"
                "Debts  (money people owe you, and money you owe; nothing moves until a payment is recorded)\n"
                "  debt add <owed|owe> <total> <who> [--usual <amt>] [--often once|monthly|3months|yearly] [--next <date>]\n"
                "           [--pot <pot|earned>] [--lent-now | --received-now]\n"
                "                                         owed = someone owes you, owe = you owe someone. --lent-now takes the\n"
                "                                         money out of earned or the pot today, --received-now adds it\n"
                "  debt list [--settled | --all]          debts, with the net position underneath\n"
                "  debt got <id> [<amount>] [--pot <pot|earned>]   they paid you back (default: the usual payment, or what is left)\n"
                "  debt pay <id> [<amount>] [--pot <pot|earned>]   you paid what you owe\n"
                "  debt passthrough <owed-id> <owe-id> <amount> [--route <amt>] [--pot <pot>]\n"
                "                                         they paid you <amount>, and you passed on --route of it (default: as\n"
                "                                         much as the other debt needs); the rest goes to --pot (default earned)\n"
                "  debt due | debt skip <id> | debt later <id> | debt history <id> | debt delete <id>\n\n"
                "Setup and settings\n"
                "  setup                                  expected pay and payday (asked on the first run)\n"
                "  settings                               show them\n"
                "  settings autopost on|off               let Pesa post your routine entries when it opens\n"
                "  settings autopay on|off                close the period by itself when the payday arrives\n"
                "  settings postafter <HH:MM>             today's routine posts only after this time (default 20:00)\n"
                "  settings autocover on|off              when earned runs out, pay the newest spending from Main savings\n"
                "  settings shortfall record|savings|carry   earned still below zero at payday: record it, take it from\n"
                "                                         savings, or carry it into the new period (default: record)\n"
                "  settings horizon day|week|period       which safe-to-spend figure leads\n"
                "  settings autobackup on|off             a backup copy once a day when Pesa opens (last 7 kept)\n"
                "  settings backupfolder <path>|default   where backups go (a synced folder is fine)\n"
                "  job                                    run the daily posting now (it also runs whenever Pesa opens)\n\n"
                "  menu                                   guided menus in six groups; type any command inside them too\n"
                "  menu <section>                         jump to one: today, status, savings, goals, catalog or log\n"
                "                                         (or a word from it, like rules, debts, wallets, settings)\n\n"
                "At any question: q leaves it, < goes back one question, Enter takes the [default]. 'menu' gives guided menus.\n\n"
                "Income and pay\n"
                "  income add <amount> <label> [--pot <wallet>] | income list      money that just arrived / this period's income\n"
                "  income pay [<amount> [--from <date>]]          the pay history; an amount is a raise from that date\n"
                "  income source add <amount> <name> [--often once|pay|monthly|3months|yearly] [--next <date>] [--pot <pot>]\n"
                "  income source list | income source remove <id>   income you expect (counted only once it arrives)\n"
                "  income due | income got <id> [<amount>] | income skip <id> | income later <id>\n\n"
                "Short-lived: category add <name> --until <date>, item add ... --until <date>, category|item until <id> <date>,\n"
                "  category|item forever <id>. They stop posting after their last day and pause themselves.\n\n"
                "Days and entries  (<date> is today, tomorrow, yesterday or 2026-11-23)\n"
                "  day [<date>]                           show a day\n"
                "  entry add <date> <item-id> [<amount>] [--savings | --wallet <wallet>] [--fee <n>]\n"
                "  entry oneoff <date> <amount> <name> [--savings | --wallet <wallet>] [--fee <n>]   (not in the catalog, no category)\n"
                "  entry pot <id> <wallet>                pay it from another wallet (its fee is worked out again)\n"
                "  entry amount|delete <id> [--day <date>]   --day skips the \"which day\" question\n"
                "  entry amount <id> <amount>\n"
                "  entry fee <id> <amount|auto>           a fee you typed (0 = none), or back to the wallet's tariff\n"
                "  entry fund <id> earned|savings\n"
                "  entry delete <id>\n\n"
                "Backups\n"
                "  backup now                             copy the whole database now\n"
                "  backup list                            the copies, newest first\n"
                "  backup restore [<number|file>]         replace everything with a backup (saves your current data first)\n"
                "  backup export                          CSV files for a spreadsheet (not locked, not a backup)\n\n"
                "Reports  (what you spent, what is normal for you, and how long a target takes)\n"
                "  report [daily|weekly|period|monthly] [--json]   spending, fees (kept apart) and the pace for that window\n"
                "  report --from <date> [--to <date>]     your own dates\n"
                "  report target goal <id> | pot <name|id> | fund <id> | <amount> [--deadline <date>] [--floor <monthly amount>] [--json]\n"
                "                                         how long a goal, a pot target or any amount takes, and whether a deadline fits\n\n"
                "Log\n"
                "  log [all|auto|edits|savings|skipped|issues] [--limit <n>]   what happened, newest first\n\n"
                "In the shell: help, exit. Names with spaces can be typed with or without \"quotes\".\n";
    }

    int dispatch(Context &ctx, const Args &args) {
        const std::string &command = args.at(0);
        if (command == "catalog") return runCatalog(ctx, args);
        if (command == "category") return runCategory(ctx, args);
        if (command == "item") return runItem(ctx, args);
        if (command == "entry") return runEntry(ctx, args);
        if (command == "day") return runDay(ctx, args);
        if (command == "rule") return runRule(ctx, args);
        if (command == "setup") return runSetup(ctx, args);
        if (command == "settings") return runSettings(ctx, args);
        if (command == "status") return runStatus(ctx, args);
        if (command == "paid") return runPaid(ctx, args);
        if (command == "period") return runPeriod(ctx, args);
        if (command == "delay") return runDelay(ctx, args);
        if (command == "income") return runIncome(ctx, args);
        if (command == "savings") return runSavings(ctx, args);
        if (command == "log") return runLog(ctx, args);
        if (command == "backup") return runBackup(ctx, args);
        if (command == "skip") return runSkip(ctx, args);
        if (command == "wipe") return runWipe(ctx, args);
        if (command == "restore") return runRestore(ctx, args);
        if (command == "goal") return runGoal(ctx, args);
        if (command == "fund") return runFund(ctx, args);
        if (command == "debt") return runDebt(ctx, args);
        if (command == "pot") return runPot(ctx, args);
        if (command == "wallet") return runWallet(ctx, args);
        if (command == "report") return runReport(ctx, args);
        if (command == "menu") return runMenu(ctx, args);
        if (command == "help" || command == "?" || command == "--help") {
            printUsage(ctx.io);
            return 0;
        }
        if (command == "job") return runJob(ctx, args);

        ctx.io.err() << "Unknown command '" << command << "'. Type 'help' to see the commands.\n";
        return 2;
    }

    int runGuarded(Context &ctx, const Args &args) {
        try {
            return dispatch(ctx, args);
        } catch (const GoBack &) {
            // < with nothing to go back to
            ctx.io.out() << "Cancelled.\n";
            return 1;
        } catch (const Cancelled &) {
            // must come before std::exception
            ctx.io.out() << "Cancelled.\n";
            return 1;
        } catch (const std::exception &e) {
            ctx.io.err() << "Error: " << e.what() << "\n";
            return 1;
        }
    }
} // namespace cli
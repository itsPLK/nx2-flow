// SPDX-License-Identifier: GPL-2.0-or-later

#include "app.h"
#include "sound.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>
#include <thread>

#include <sys/stat.h>

#include "covers.h"
#include "platform.h"
#include "transfer.h"

namespace Flow {

using namespace SwitchFrontend::Ui;

namespace {

constexpr int kRowH = 52;
constexpr int kRowGap = 8;
constexpr int kPickerRows = 8;
constexpr int kSettingsVisible = 7;
constexpr int kSavesVisible = 6;
constexpr int kLogVisible = 21;

// The rows of a game's options, of the settings.
enum SheetRow { kSheetLog, kSheetModsOn, kSheetMods, kSheetHooks, kSheetSaves, kSheetStart, kSheetDonor, kSheetSelf, kSheetWhole, kSheetAdvanced, kSheetViewLog, kSheetPlace = 40 };

// What the whole-RomFS option does, for the settings and a game's options.
constexpr const char* kWholeHelp =
    "Needs a fork of kaiHEN that has this; stock kaiHEN ignores it, and the game starts as with Off. On (the default): the game's "
    "romfs.bin is served as its whole RomFS, in place of the title's, instead of having its files laid over the title's one by "
    "one. A large game (one of many thousands of files) can then start with all of its files. A game whose files are a romfs/ "
    "folder can't use it.";

// The rows of the screen before a start through LayeredFS (the game's options for it alone) that the full options have not.
constexpr int kSheetAsk = 100, kSheetGo = 101;

// The red question before a title's save is enlarged.
constexpr const char* kEnlargeText =
    "IMPORTANT, READ THIS FIRST. The save of each user of the title the game runs in place of is made as large as the game asks "
    "(or, when its size isn't known, as large as most games fit in). This writes to the console's own save system and can't be "
    "undone: a save can't be made smaller again. If it goes wrong (the console turned off, the card taken out, an error), that "
    "title's save can be damaged or lost, and in the worst case the console's storage of saves. Each save is copied to the card "
    "first (/nx2/.donor-saves/<title>/before-enlarge/), and nothing more protects them. It was tried on a few saves only. Do you "
    "agree, at your own risk?";

// The red question before a 32-bit game starts in place of a title whose kind can't be read.
constexpr const char* kBitsSure =
    "This game is 32-bit, and whether the title it would run in place of is 32-bit too can't be read on this console. Most games "
    "are 64-bit: in place of one, the console closes the game with an error as it starts. Nothing is damaged by that, but the "
    "title's saves stay swapped and its place stays taken until nx2-flow is opened again. If the screen stays black, open the "
    "title the homebrew menu runs over plainly first (A only), close it, then open it again holding R.";

/// All the files of a folder of the card, and of the folders in it, in bytes.
std::uint64_t TreeSize(const std::string& card_path, int depth = 0) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(card_path, &files);
    std::uint64_t total = 0;
    for (const std::string& f : files) {
        struct stat st {};
        if (stat(OnCard(card_path + "/" + f).c_str(), &st) == 0) {
            total += static_cast<std::uint64_t>(st.st_size);
        }
    }
    if (depth < 8) {
        for (const std::string& d : folders) {
            total += TreeSize(card_path + "/" + d, depth + 1);
        }
    }
    return total;
}

// Where the console's keys are looked for, to unpack an NSP file (Lockpick_RCM writes them there).
constexpr const char* kKeys = "/switch/prod.keys";

/// The folder of a game's saves while it runs through LayeredFS (one folder per user in it): apart from the game loader's,
/// which keeps one save for all.
std::string LayeredSlotFolder(const Game& game, const std::string& slot) {
    if (game.Nx2Layered()) {
        // (nx2-layered's own folder: its slots, save-lfs and save-lfs-<N>, so that both tools go on from the same saves)
        return slot.empty() || slot == "default" ? game.path + "/save-lfs" : game.path + "/save-lfs-" + slot;
    }
    return slot.empty() || slot == "default" ? game.Folder() + "/lfs-save" : game.Folder() + "/lfs-saves/" + slot;
}

/// The same game's NUP file, listed with its folder, or null.
const Game* NupDup(const Game& game) {
    for (const Game& d : game.dups) {
        if (d.form == Game::Form::Nup) {
            return &d;
        }
    }
    return nullptr;
}

std::string OneLine(std::string s) {
    for (char& ch : s) {
        if (ch == '\n') {
            ch = ' ';
        }
    }
    return s;
}

// The folder of a mod set, as the loader picks it: mods/ for none, modsets/<name>/ for one.
static std::string folder_of_set(const Game& game, const std::string& set) {
    return game.Folder() + (set.empty() ? "/mods" : "/modsets/" + set);
}

// The mods checked for a start through LayeredFS (game.cfg's modson: names of folders of modsets/, a | between them).
constexpr int kSheetModItem = 200;  // (a row for each mod set: kSheetModItem + its place in mod_sets)
constexpr int kSheetSdSaves = 150;  // (the game's saves straight on the card, or swapped with the title's)
constexpr int kSheetStandin = 151;  // (the service stand-in module, put in the game's code or not)
constexpr int kSheetGpu = 152;      // (graphics memory, main.npdm's word 0x10: the game's own, or forced; LayeredFS)
// (Graphics memory, forced: the numbers offered, in MB; 0 the game's own)
constexpr int kGpuChoices[] = {0, 32, 48, 64, 96, 128, 192, 256, 384, 512};
int GpuForced(const std::string& said) {
    const int mb = std::atoi(said.c_str());
    return mb > 0 && mb <= 4096 ? mb : 0;
}
// The service stand-in (game.cfg's standin=on|off): on by default (since the module loads in native games too: tried with
// several, 2026-12-01), and to be turned off for a game that closes as it starts. Never for a 32-bit game (the module is
// 64-bit code).
static bool standin_default(int kind) { return kind != 4; }
static bool standin_on(const std::string& said, int kind) {
    return kind != 4 && (said == "on" || (said != "off" && standin_default(kind)));
}
static std::vector<std::string> mods_checked(const std::string& said) {
    std::vector<std::string> names;
    std::size_t at = 0;
    while (at <= said.size()) {
        const std::size_t bar = said.find('|', at);
        const std::string name = said.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
        if (!name.empty()) {
            names.push_back(name);
        }
        if (bar == std::string::npos) {
            break;
        }
        at = bar + 1;
    }
    return names;
}

enum AdvancedRow { kAdvancedMemory, kAdvancedRoom, kAdvancedLearn };
enum SettingRow { kSetFolder, kSetSource, kSetUsbSpeed, kSetPcHost, kSetStart, kSetWhole, kSetShelf, kSetCovers, kSetCases, kSetTheme, kSetDownload, kSetTransfer, kSetCap, kSetRescan, kSetDups, kSetFiles,
                  kSetRenderer, kSetFps, kSetEndless, kSetViews, kSetDump, kSetSounds, kSetMusic, kSetLabels, kSetProgress };

// What the two advanced numbers may be (docs/layout.md), and the steps the pad takes.
constexpr int kMemoryLow = 2048, kMemoryHigh = 12288, kMemoryStep = 128, kMemoryConsole = 8992;
constexpr int kRoomLow = 128, kRoomHigh = 2048, kRoomStep = 64, kRoomDefault = 1024;

// The paces the receiver can be held to, KB a second (0: none). Any other number can be
// written in menu.cfg by hand.
constexpr int kCapChoices[] = {0, 512, 1024, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152};

std::string LowerCase(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::string Value(const Settings& cfg, const char* key) {
    const auto it = cfg.find(key);
    return it == cfg.end() ? std::string{} : it->second;
}

int Number(const std::string& text, int fallback) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos || text.size() > 7) {
        return fallback;
    }
    return std::atoi(text.c_str());
}

/// A number one step on, between two ends, with "automatic" (empty) beyond both of them.
std::string Step(const std::string& now, int dir, int lowest, int highest, int step) {
    if (now.empty()) {
        return std::to_string(dir > 0 ? lowest : highest);
    }
    const int v = std::clamp(Number(now, lowest), lowest, highest);
    if (dir > 0) {
        return v >= highest ? std::string{} : std::to_string(std::min(highest, lowest + ((v - lowest) / step + 1) * step));
    }
    return v <= lowest ? std::string{} : std::to_string(std::max(lowest, lowest + ((v - lowest + step - 1) / step - 1) * step));
}

std::string CapText(int kbps) {
    if (kbps <= 0) {
        return "No limit";
    }
    if (kbps % 1024 == 0) {
        return std::to_string(kbps / 1024) + " MB/s";
    }
    if (kbps == 512) {
        return "0.5 MB/s";
    }
    return std::to_string(kbps) + " KB/s";
}

std::string Megabytes(double bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", bytes / 1048576.0);
    return text;
}

std::string Count(std::size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

void Dim(Canvas& c) {
    c.FillRect(0, 0, c.Width(), c.Height(), g_theme_light ? MakeColor(0xF2, 0xF2, 0xF2, 0xC8) : MakeColor(0x10, 0x11, 0x13, 0xC8));
}

/// Wraps pre-sanitized log lines to `max_w`, preserving blank lines and hard-breaking
/// space-free tokens (paths, hex dumps, separator rules) on UTF-8 codepoint boundaries.
std::vector<std::string> WrapLogLines(Font& font, const std::vector<std::string>& raw_lines, int size, int max_w) {
    std::vector<std::string> out;
    out.reserve(raw_lines.size());
    for (const std::string& raw : raw_lines) {
        if (raw.empty()) {
            out.emplace_back();
            continue;
        }
        if (font.Measure(raw, size) <= max_w) {
            out.push_back(raw);
            continue;
        }
        std::size_t pos = 0;
        while (pos < raw.size()) {
            std::size_t end = pos;
            std::size_t last_space = std::string::npos;
            while (end < raw.size()) {
                std::size_t next = end + 1;
                while (next < raw.size() && (static_cast<unsigned char>(raw[next]) & 0xC0) == 0x80) {
                    ++next;
                }
                if (font.Measure(std::string_view(raw).substr(pos, next - pos), size) > max_w) {
                    break;
                }
                if (raw[end] == ' ') {
                    last_space = end;
                }
                end = next;
            }
            if (end == pos) {
                // Ensure forward progress even if a single glyph exceeds max_w.
                end = pos + 1;
                while (end < raw.size() && (static_cast<unsigned char>(raw[end]) & 0xC0) == 0x80) {
                    ++end;
                }
            } else if (end < raw.size() && last_space != std::string::npos && last_space > pos) {
                end = last_space;
            }
            out.push_back(raw.substr(pos, end - pos));
            pos = end;
            if (pos < raw.size() && raw[pos] == ' ') {
                ++pos;
            }
        }
    }
    return out;
}

std::vector<Nup::Part> NupPartsOf(const Game& game) {
    std::vector<Nup::Part> out;
    out.reserve(game.parts.size());
    for (const Game::Part& part : game.parts) {
        out.push_back({OnCard(part.path), part.size});
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Settings and the library

void App::PreStart() {
    if (pre_started) {
        return;
    }
    pre_started = true;
    font.InitLibrary();
    LoadSettings();
    ApplyTheme(light);
}

void App::Start() {
    PreStart();
    host = Platform::QueryHost();
    lfs = Platform::LayeredFs();
    // (a game an earlier start put in a title's place, and its saves, put back before anything else: whatever kaiHEN is now)
    if (std::string said; !Platform::PutBackLayered(said)) {
        PutQuestion(Ask::Told, "Not everything could be put back", said, "OK", "Back", true);
    }
    LoadSettings();
    LoadAllStyles();
    if (!Sound::Start(sound_why)) {
        sound_why = "No sound: " + sound_why + ".";
    }
    ApplyLook();
    Covers::EnsureFolders();
    if (games_folder == kDefaultGames) {
        MakeFolders(kDefaultGames); // (so that there is somewhere to put the first game)
    }
    // (a source kept from before that the kaiHEN now on the card can't read games from: the SD card, and said; the choice
    // stays in menu.cfg for when it can)
    const bool source_refused = !SourceAllowed(Source());
    if (source_refused) {
        source_usb = source_pc = false;
    }
    Rescan();
    if (source_usb || source_pc) {
        StartUsbScan(); // (the drive's games, or the PC's: listed when its thread has read it)
    }
    if (source_refused) {
        Notice("Games from the SD card: a USB drive or a PC needs the nx2 fork's hen/main and ro/main on the card", true);
    }
    NoteCard(true);
    ResumeCut();
}

void App::NoteCard(bool ask) {
    const std::string path = std::string{kCache} + "/card.txt";
    const Settings was = ReadSettings(path);
    std::uint64_t total = 0, free = 0;
    Parts::CardSpace(OnCard("/"), total, free);
    if (card_kind <= 0 && Value(was, "size") == std::to_string(total) && !Value(was, "fs").empty()) {
        // (the same card as last time: its kind as it was found then)
        const std::string fs = Value(was, "fs");
        card_kind = fs == "exfat" ? 2 : fs == "fat32" ? 1 : 0;
    }
    if (card_kind <= 0 && ask) {
        MakeFolders(kCache);
        card_kind = Parts::CardKind(OnCard(kCache));
    }
    const std::string fs = card_kind == 2 ? "exfat" : card_kind == 1 ? "fat32" : "";
    Transfer::SetCardKind(fs);
    Settings now;
    now["fs"] = fs.empty() ? "unknown" : fs;
    now["size"] = std::to_string(total);
    now["free"] = std::to_string(free);
    now["by"] = std::string{kName} + " " + kVersion;
    if (now != was) {
        MakeFolders(kCache);
        WriteSettings(path, now);
    }
}

void App::LoadSettings() {
    const Settings cfg = ReadSettings(kMenuCfg);
    if (const std::string v = Value(cfg, "games"); !v.empty()) {
        games_folder = v;
        while (games_folder.size() > 1 && games_folder.back() == '/') {
            games_folder.pop_back();
        }
    }
    style_wanted = Value(cfg, "style"); // (its id; an earlier version wrote the flow's name, which is the same in lower case)
    styles_off.clear();
    for (std::string list = Value(cfg, "styles_off"); !list.empty();) {
        const std::size_t comma = list.find(',');
        styles_off.insert(list.substr(0, comma));
        list = comma == std::string::npos ? std::string{} : list.substr(comma + 1);
    }
    start_layered = Value(cfg, "start") != "loader";
    source_usb = Value(cfg, "source") == "usb";
    source_pc = Value(cfg, "source") == "pc";
    pc_host = Value(cfg, "pc_host");
    whole_romfs = Value(cfg, "whole") != "off";
    renderer = Value(cfg, "renderer");
    if (renderer != "gpu" && renderer != "software") {
        renderer = "auto";
    }
    show_fps = Value(cfg, "fps") == "on";
    endless = Value(cfg, "endless") != "off";
    show_labels = Value(cfg, "labels") != "off";
    progress_screens = Value(cfg, "progress") != "off";
    unpack_keep = Value(cfg, "unpack_keep") == "on";
    romfs_parts = Value(cfg, "romfs_parts") == "always";
    Extract::SetRomfsAlwaysInParts(romfs_parts);
    const auto level = [&](const char* key) {
        const std::string v = Value(cfg, key);
        return v == "off" ? 0 : v == "low" ? 1 : v == "high" ? 3 : 2;
    };
    sound_level = level("sounds");
    music_level = level("music");
    covers_shown = Value(cfg, "covers") != "hidden";
    cases = Value(cfg, "cases") != "off";
    light = Value(cfg, "theme") == "light";
    transfer_kbps = Number(Value(cfg, "transfer_kbps"), 0);
    transfer_block_kb = Number(Value(cfg, "transfer_block_kb"), 1024);
    transfer_queue = Number(Value(cfg, "transfer_queue"), 8);
    transfer_rcvbuf_kb = Number(Value(cfg, "transfer_rcvbuf_kb"), 256);
    // (written by hand, to try a file in parts on a card that takes it whole: the menu never sets it)
    transfer_split_mb = Number(Value(cfg, "split"), 0);
}

void App::SaveSettings() {
    Settings cfg = ReadSettings(kMenuCfg); // (a key this version doesn't know is kept)
    cfg["games"] = games_folder;
    cfg["start"] = start_layered ? "layered" : "loader";
    cfg["source"] = source_pc ? "pc" : source_usb ? "usb" : "sd";
    cfg["pc_host"] = pc_host;
    cfg["whole"] = whole_romfs ? "on" : "off";
    cfg["renderer"] = renderer;
    cfg["fps"] = show_fps ? "on" : "off";
    cfg["endless"] = endless ? "on" : "off";
    cfg["labels"] = show_labels ? "on" : "off";
    cfg["progress"] = progress_screens ? "on" : "off";
    cfg["unpack_keep"] = unpack_keep ? "on" : "off";
    cfg["romfs_parts"] = romfs_parts ? "always" : "auto";
    static const char* const kLevels[] = {"off", "low", "medium", "high"};
    cfg["sounds"] = kLevels[std::clamp(sound_level, 0, 3)];
    cfg["music"] = kLevels[std::clamp(music_level, 0, 3)];
    cfg["view"] = std::to_string(view);
    if (style >= 0 && style < static_cast<int>(styles.size())) {
        cfg["style"] = styles[style].id;
    }
    std::string off;
    for (const std::string& id : styles_off) {
        off += (off.empty() ? "" : ",") + id;
    }
    cfg["styles_off"] = off;
    cfg["covers"] = covers_shown ? "shown" : "hidden";
    cfg["cases"] = cases ? "on" : "off";
    cfg["theme"] = light ? "light" : "dark";
    // The receiver's four numbers are always written, so that whoever opens the file finds them.
    cfg["transfer_kbps"] = std::to_string(transfer_kbps);
    cfg["transfer_block_kb"] = std::to_string(transfer_block_kb);
    cfg["transfer_queue"] = std::to_string(transfer_queue);
    cfg["transfer_rcvbuf_kb"] = std::to_string(transfer_rcvbuf_kb);
    if (!WriteSettings(kMenuCfg, cfg)) {
        Notice("The settings couldn't be written to the card", true);
    }
    settings_changed = false;
}

void App::Finish() {
    StopUsbScan();
    if (settings_changed) {
        SaveSettings();
    }
}

void App::Rescan() {
    const std::string keep = Selected() ? Selected()->path : std::string{};
    library = source_usb || source_pc ? UsbGames() : ScanGames(games_folder);
    for (Game& game : library) {
        if (!game.id.empty()) {
            game.slot = Value(ReadSettings(game.Folder() + "/game.cfg"), "save");
        }
    }
    std::vector<Game> homebrew = ScanHomebrew();
    library.insert(library.end(), std::make_move_iterator(homebrew.begin()), std::make_move_iterator(homebrew.end()));
    Covers::Reset();
    made.clear();
    if (views.empty()) {
        LoadViews();
    }
    BuildView(keep);
}

// ---------------------------------------------------------------------------------------------
// Games on a USB drive (Settings > Games from)

//
// The drive is read on a thread of its own: opening it waits for the drive, measures it and copies each game's small files
// to the card, which takes seconds, and the menu keeps drawing and answering meanwhile. While that thread runs
// (usb_scanning) the menu's own thread never calls the drive; it takes the thread's result in PollUsbScan.

namespace {
struct UsbScanResult {
    std::vector<UsbFound> found;
    std::string why;
    Platform::UsbSpeed speed;
    // (a PC's: where it is, and how the console reaches it)
    std::string host;
    bool wifi{};
    unsigned bars{};
};
// What a USB drive must read at, in MB/s in a row. Under kUsbTooSlow no game is worth starting (minutes of loading, sound
// and video that stop, a game that gives up). A game of the first Switch is made for its game card and a microSD card (some
// 25 to 90 MB/s): from kUsbSwitch1Fine on it loads as it does there. A Switch 2 game is made for storage that reads
// hundreds of MB/s (the console's own, a microSD Express card, its game card): under kUsbSwitch2Slow, which is every drive on
// a USB 2.0 link, it is warned of in full; under kUsbSwitch2Fine it is said.
constexpr double kUsbTooSlow = 10, kUsbSwitch1Fine = 25, kUsbSwitch2Slow = 100, kUsbSwitch2Fine = 300;

/// How a drive's speed sits with a game: 0 nothing to say, 1 said, 2 warned of, 3 too slow for any game.
int UsbSpeedLevel(double mbs, bool switch2) {
    if (mbs <= 0) {
        return 0; // (not measured: nothing known)
    }
    if (mbs < kUsbTooSlow) {
        return 3;
    }
    if (switch2) {
        return mbs < kUsbSwitch2Slow ? 2 : mbs < kUsbSwitch2Fine ? 1 : 0;
    }
    return mbs < kUsbSwitch1Fine ? 1 : 0;
}

std::string SpeedText(double mbs) {
    char text[32];
    std::snprintf(text, sizeof text, mbs < 10 ? "%.1f MB/s" : "%.0f MB/s", mbs);
    return text;
}

const char* UsbLinkName(unsigned packet) {
    return packet >= 1024 ? "USB 3" : packet == 512 ? "USB 2.0" : packet ? "USB 1.1" : "";
}

/// What the measured speed means for games, in a sentence.
std::string UsbSpeedVerdict(double mbs) {
    if (mbs < kUsbTooSlow) {
        return "Too slow for games: use a faster drive, a USB 3 one if the port takes it, or the SD card.";
    }
    if (mbs < kUsbSwitch1Fine) {
        return "Slow: games of the first Switch load slowly and may pause; Switch 2 games aren't advised from it.";
    }
    if (mbs < kUsbSwitch2Slow) {
        return "Fine for games of the first Switch. Switch 2 games are made for much faster storage: they load slowly from it and "
               "may fail.";
    }
    if (mbs < kUsbSwitch2Fine) {
        return "Good for games of the first Switch; Switch 2 games may load slowly.";
    }
    return "Good for games of both consoles.";
}
std::thread g_usb_thread;
std::atomic<bool> g_usb_done{false}, g_usb_cancel{false};
UsbScanResult g_usb_result; // (the thread's; the menu reads it once g_usb_done is set)
// What the thread reads: a USB drive, or a PC at g_scan_host (empty: found by asking the network). Set before it starts.
bool g_scan_pc = false;
std::string g_scan_host;

/// The thread: the drive opened and measured, its game folders found, and what the shelf shows of each copied to the card.
void ScanUsbDrive() {
    UsbScanResult r;
    const bool pc = g_scan_pc;
    r.host = g_scan_host;
    const auto list_of = [pc](const std::string& path) { return pc ? Platform::PcList(path) : Platform::UsbList(path); };
    const bool open = pc ? (!r.host.empty() || Platform::PcFind(r.host, r.why)) && Platform::PcOpen(r.host, r.why)
                         : Platform::UsbOpen(r.why);
    if (open) {
        if (pc) {
            r.wifi = Platform::PcWifi(r.bars);
        } else {
            r.speed = Platform::UsbMeasured();
        }
        // the game folders: a romfs.bin (a file, or a folder of parts), with its exefs/ beside it or in its folder on the card
        // (copied there by hand), at the drive's root and a few folders down
        std::vector<std::pair<std::string, int>> todo{{"", 0}};
        std::vector<std::pair<std::string, bool>> found; // (the folder, and whether its exefs/ is there)
        while (!todo.empty() && found.size() < 300 && !g_usb_cancel) {
            const auto [dir, depth] = todo.back();
            todo.pop_back();
            const std::vector<Platform::UsbEntry> list = list_of(dir.empty() ? "/" : dir);
            bool exefs = false, romfs = false;
            for (const Platform::UsbEntry& e : list) {
                exefs = exefs || (e.folder && e.name == "exefs");
                romfs = romfs || e.name == "romfs.bin";
            }
            if (romfs && !dir.empty()) {
                found.push_back({dir, exefs});
                continue;
            }
            if (depth < 4) {
                for (const Platform::UsbEntry& e : list) {
                    if (e.folder && !e.name.empty() && e.name[0] != '.' && e.name != "System Volume Information") {
                        todo.push_back({dir + "/" + e.name, depth + 1});
                    }
                }
            }
        }
        std::set<std::string> names;
        for (const auto& [dir, code_there] : found) {
            if (g_usb_cancel) {
                break;
            }
            // its folder on the card: the drive's folder's name (another of the same name gets the one above it too)
            const std::string parent = pc ? kPcGames : kUsbGames;
            std::string name = FolderNameFor(dir.substr(dir.rfind('/') + 1), "game", parent);
            if (names.count(name)) {
                const std::size_t up = dir.rfind('/', dir.rfind('/') - 1);
                name = FolderNameFor(dir.substr(up + 1, dir.rfind('/') - up - 1) + " - " + name, "game", parent);
            }
            names.insert(name);
            const std::string home = std::string{pc ? kPcGames : kUsbGames} + "/" + name;
            MakeFolders(home + "/exefs");
            // what the shelf shows of it, copied once: its program's header (its id and kind), its name, its icon
            std::string why;
            for (const char* file : {"/exefs/main.npdm", "/info.txt", "/control.nacp", "/icon.jpg", "/icon.png"}) {
                const std::string at = dir + file;
                const std::string folder = at.substr(0, at.rfind('/'));
                bool there = false;
                std::uint64_t size = 0;
                for (const Platform::UsbEntry& e : list_of(folder)) {
                    if (!e.folder && "/" + e.name == at.substr(at.rfind('/'))) {
                        there = true, size = e.size;
                    }
                }
                struct stat st;
                const bool have = stat(OnCard(home + file).c_str(), &st) == 0 && static_cast<std::uint64_t>(st.st_size) == size;
                if (there && !have) {
                    if (pc) {
                        Platform::PcCopy(at, home + file, why);
                    } else {
                        Platform::UsbCopy(at, home + file, why);
                    }
                }
            }
            r.found.push_back({dir, home, code_there,
                               pc ? Platform::PcImageSize(dir + "/romfs.bin") : Platform::UsbImageSize(dir + "/romfs.bin")});
        }
        if (r.found.empty() && !g_usb_cancel) {
            r.why = "no game folders on it (a romfs.bin and its exefs/)";
        }
        if (pc) {
            // how fast the PC serves, read as a game reads: of the first game's image
            if (!r.found.empty() && !g_usb_cancel) {
                r.speed.row = Platform::PcMeasure(r.found.front().dir + "/romfs.bin");
            }
            Platform::PcClose(); // (a start connects again for the game's code; HEN makes its own connection for the image)
        }
    }
    g_usb_result = std::move(r);
    g_usb_done = true;
}
} // namespace

void App::StartUsbScan() {
    if (usb_scanning) {
        // (the one running is of a drive or a choice that changed: once more as it ends)
        usb_stale = true;
        g_usb_cancel = true;
        return;
    }
    usb_stale = false;
    g_usb_done = false;
    g_usb_cancel = false;
    usb_scanning = true;
    g_scan_pc = source_pc;
    g_scan_host = pc_host;
    g_usb_thread = std::thread{ScanUsbDrive};
    Notice(source_pc ? "Looking for the PC's games..." : "Reading the USB drive...");
}

void App::StopUsbScan() {
    if (!usb_scanning) {
        return;
    }
    g_usb_cancel = true;
    g_usb_thread.join(); // (it ends at its next step: a second or two at most)
    usb_scanning = usb_stale = false;
}

void App::PollUsbScan() {
    if (!usb_scanning) {
        return;
    }
    if (!g_usb_done) {
        if ((source_usb || source_pc) && notice_left < 1.0f) {
            Notice(g_scan_pc ? "Looking for the PC's games..." : "Reading the USB drive..."); // (said for as long as it takes)
        }
        return;
    }
    g_usb_thread.join();
    usb_scanning = false;
    if ((g_scan_pc ? !source_pc : !source_usb) || usb_stale) {
        // (another source was chosen meanwhile, or this one is to be read once more)
        if (!g_scan_pc) {
            Platform::UsbClose();
        }
        usb_stale = false;
        if (source_usb || source_pc) {
            StartUsbScan();
        }
        return;
    }
    usb_found = std::move(g_usb_result.found);
    usb_why = std::move(g_usb_result.why);
    usb_speed = g_usb_result.speed;
    usb_watch = 0.5f;
    if (source_pc) {
        pc_found = g_usb_result.host;
        pc_wifi = g_usb_result.wifi;
        pc_bars = g_usb_result.bars;
        Rescan();
        if (!usb_why.empty()) {
            Notice("PC: " + usb_why, true);
        } else {
            Notice("Games from the PC at " + pc_found + ": " + Count(usb_found.size(), "game", "games") +
                   (usb_speed.row > 0 ? ". It serves at " + SpeedText(usb_speed.row) : "") +
                   (pc_wifi ? " over Wi-Fi" : " over the cable"));
        }
        return;
    }
    Rescan();
    if (!usb_why.empty()) {
        Notice("USB drive: " + usb_why, true);
    } else {
        Notice("Games from the USB drive: " + Count(usb_found.size(), "game", "games") +
               (usb_speed.row > 0 ? ". It reads at " + SpeedText(usb_speed.row) : ""));
    }
}

/// The drive's games as its thread found them, each read again from its small folder on the card.
std::vector<Game> App::UsbGames() const {
    std::vector<Game> out;
    for (const UsbFound& f : usb_found) {
        Game game = FolderGame(f.home);
        game.usb_image = "usb:" + f.dir + "/romfs.bin";
        game.usb_code = f.code ? f.dir + "/exefs" : std::string{};
        game.size = f.size;
        const std::string where = source_pc ? "the PC" : "the USB drive";
        if (source_pc) {
            game.net_host = pc_found;
        }
        game.note = "On " + where + " (" + f.dir + ")";
        if (!game.size && game.error.empty()) {
            game.error = "its romfs.bin on " + where + " can't be read";
        }
        if (!f.code && !Exists(f.home + "/exefs/main") && game.error.empty()) {
            game.error = "its code isn't on " + where + " (exefs/ beside romfs.bin) or in " + f.home + "/exefs";
        }
        out.push_back(std::move(game));
    }
    std::sort(out.begin(), out.end(), [](const Game& a, const Game& b) { return LowerCase(a.title) < LowerCase(b.title); });
    return out;
}

bool App::SourceAllowed(int which) const {
    return which == 0 || (which == 1 ? Platform::HenReadsUsb() : Platform::HenReadsNet());
}

void App::SetSource(int which, int step) {
    // a USB drive or a PC only with the kaiHEN that reads games from it: passed over otherwise, and said
    bool passed = false;
    for (int tries = 0; tries < 2 && !SourceAllowed(which); ++tries) {
        passed = true;
        which = (which + (step < 0 ? 2 : 1)) % 3;
    }
    if (passed) {
        Notice("Not with this card's kaiHEN: a USB drive or a PC needs the nx2 fork's hen/main and ro/main", true);
    }
    if (which == Source()) {
        return;
    }
    const bool was_usb = source_usb;
    source_usb = which == 1;
    source_pc = which == 2;
    settings_changed = true;
    usb_found.clear();
    usb_why.clear();
    usb_speed = {};
    pc_found.clear();
    if (which != 0) {
        Rescan(); // (nothing of the drive or the PC yet: what else the shelf shows)
        if (!usb_scanning && was_usb) {
            Platform::UsbClose();
        }
        StartUsbScan(); // (its games: listed when the thread has read it; one running for another source ends first)
        return;
    }
    if (usb_scanning) {
        g_usb_cancel = true; // (its thread is let end; the drive is let go then, in PollUsbScan)
    } else if (was_usb) {
        Platform::UsbClose();
    }
    // (listing the card can take a few seconds: said first, done the next frame)
    Notice("Reading the SD card...");
    source_pending = true;
}

void App::FinishSource() {
    source_pending = false;
    Rescan();
    if (!source_usb) {
        Notice("Games from the SD card: " + Count(games.size(), "game", "games"));
    }
}

// ---------------------------------------------------------------------------------------------
// Views and their folders

namespace {
constexpr const char* kViewsFile = "/nx2-flow/views.txt";

bool IsSwitch2(const Game& g) {
    return g.id.rfind("04", 0) == 0 || g.kind == 2 || g.kind == 3 || (g.form == Game::Form::Nup && g.id.empty());
}
bool IsSwitch1(const Game& g) {
    return g.IsGame() && !IsSwitch2(g);
}
} // namespace

void App::LoadViews() {
    views.clear();
    // views.txt, lines of fields apart by tabs: "view <name> <source> [style]", then its "pick <path>" lines, and its
    // "folder <name>" lines each followed by its "in <path>" lines
    if (std::FILE* f = std::fopen(OnCard(kViewsFile).c_str(), "rb")) {
        char line[1200];
        while (std::fgets(line, sizeof line, f)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            std::vector<std::string> field;
            for (std::size_t at = 0;;) {
                const std::size_t tab = text.find('\t', at);
                field.push_back(text.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
                if (tab == std::string::npos) {
                    break;
                }
                at = tab + 1;
            }
            if (field[0] == "view" && field.size() >= 3) {
                ViewDef v;
                v.name = field[1];
                v.source = field[2];
                v.style = field.size() >= 4 ? field[3] : std::string{};
                views.push_back(std::move(v));
            } else if (views.empty()) {
                continue;
            } else if (field[0] == "pick" && field.size() >= 2) {
                views.back().picks.push_back(field[1]);
            } else if (field[0] == "folder" && field.size() >= 2) {
                views.back().folders.push_back({field[1], {}, field.size() >= 3 ? field[2] : std::string{}});
            } else if (field[0] == "in" && field.size() >= 2 && !views.back().folders.empty()) {
                views.back().folders.back().members.push_back(field[1]);
            }
        }
        std::fclose(f);
    }
    if (views.empty()) {
        views = {{"All games", "games", {}, {}, {}}, {"Switch 2", "switch2", {}, {}, {}}, {"Switch 1", "switch1", {}, {}, {}},
                 {"Homebrew", "homebrew", {}, {}, {}}, {"Everything", "all", {}, {}, {}}};
    }
    view = std::clamp(Number(Value(ReadSettings(kMenuCfg), "view"), 0), 0, static_cast<int>(views.size()) - 1);
}

void App::SaveViews() {
    MakeFolders(kHome);
    std::FILE* f = std::fopen(OnCard(kViewsFile).c_str(), "wb");
    if (!f) {
        Notice("The views couldn't be written to the card", true);
        return;
    }
    std::fprintf(f, "# nx2-flow's views: view<tab>name<tab>source (games, switch2, switch1, homebrew, all, picks)[<tab>style],\n"
                    "# then pick<tab>path lines (picks), and folder<tab>name[<tab>colour] lines each followed by in<tab>path lines.\n");
    for (const ViewDef& v : views) {
        std::fprintf(f, "view\t%s\t%s%s%s\n", v.name.c_str(), v.source.c_str(), v.style.empty() ? "" : "\t", v.style.c_str());
        for (const std::string& p : v.picks) {
            std::fprintf(f, "pick\t%s\n", p.c_str());
        }
        for (const ViewDef::Folder& fo : v.folders) {
            std::fprintf(f, "folder\t%s%s%s\n", fo.name.c_str(), fo.color.empty() ? "" : "\t", fo.color.c_str());
            for (const std::string& p : fo.members) {
                std::fprintf(f, "in\t%s\n", p.c_str());
            }
        }
    }
    std::fclose(f);
}

std::string App::ViewKey() const {
    std::string key = views.empty() ? std::string{"all"} : views[view].name;
    if (!open_group.empty()) {
        key += "-" + open_group;
    }
    for (char& ch : key) {
        if (!std::isalnum(static_cast<unsigned char>(ch))) {
            ch = '_';
        }
    }
    return key;
}

void App::BuildView(const std::string& keep) {
    games.clear();
    if (views.empty()) {
        games = library;
    } else {
        const ViewDef& v = views[view];
        const auto shown = [&](const Game& g) {
            if (v.source == "games") {
                return g.IsGame();
            }
            if (v.source == "switch2") {
                return g.IsGame() && IsSwitch2(g);
            }
            if (v.source == "switch1") {
                return IsSwitch1(g);
            }
            if (v.source == "homebrew") {
                return g.form == Game::Form::Homebrew;
            }
            if (v.source == "picks") {
                return std::find(v.picks.begin(), v.picks.end(), g.path) != v.picks.end();
            }
            return true; // (all)
        };
        // (folders, where the style shows them: what is in one isn't at the top)
        // (folders only in a grid style that says it shows them)
        const bool folders = !styles.empty() && styles[style].folders && (styles[style].arrange || styles[style].navigation == "grid") &&
                             !v.folders.empty();
        if (folders && !open_group.empty()) {
            for (const ViewDef::Folder& fo : v.folders) {
                if (fo.name == open_group) {
                    for (const Game& g : library) {
                        if (std::find(fo.members.begin(), fo.members.end(), g.path) != fo.members.end()) {
                            games.push_back(g);
                        }
                    }
                }
            }
        } else {
            open_group.clear();
            std::set<std::string> inside;
            if (folders) {
                for (const ViewDef::Folder& fo : v.folders) {
                    Game group;
                    group.form = Game::Form::Group;
                    group.title = fo.name;
                    group.path = "folder:" + fo.name;
                    group.members = fo.members;
                    group.tint = FolderColorOf(fo.color);
                    group.note = Count(fo.members.size(), "thing", "things");
                    games.push_back(std::move(group));
                    inside.insert(fo.members.begin(), fo.members.end());
                }
            }
            for (const Game& g : library) {
                if (shown(g) && !inside.count(g.path)) {
                    games.push_back(g);
                }
            }
        }
    }
    selected = 0;
    for (std::size_t k = 0; k < games.size(); ++k) {
        if (games[k].path == keep) {
            selected = static_cast<int>(k);
        }
    }
    position = static_cast<float>(selected);
    lap = 0;
    flipped = false;
    flip = 0.0f;
    slots_for.clear();
}

void App::StepView(int dir) {
    if (views.empty()) {
        return;
    }
    const int n = static_cast<int>(views.size());
    view = ((view + dir) % n + n) % n;
    open_group.clear();
    BuildView();
    if (!views[view].style.empty()) {
        for (std::size_t k = 0; k < styles.size(); ++k) {
            if (styles[k].id == views[view].style) {
                UseStyle(static_cast<int>(k));
            }
        }
    }
    settings_changed = true;
    Notice("View: " + views[view].name + "  (" + Count(games.size(), "thing", "things") + ")");
}

bool App::ShelfLoops() const {
    // (endless where the games run from side to side; not a pile, whose games go under the floor)
    return endless && games.size() > 1 && !styles.empty() && styles[style].endless;
}

void App::Notice(std::string text, bool error) {
    if (error) {
        Sound::Effect("error");
    }
    notice = std::move(text);
    notice_error = error;
    notice_left = 5.0f;
}

Game* App::Selected() {
    return selected >= 0 && selected < static_cast<int>(games.size()) ? &games[selected] : nullptr;
}

float App::FramePause() const {
    if (mode == Mode::Transfer) {
        return Transfer::Look().busy ? 0.08f : 0.02f;
    }
    if (mode == Mode::Unpack || mode == Mode::Cutting) {
        return 0.1f; // (the thread that unpacks has the processor)
    }
    return 0.0f;
}

void App::SetRenderer(bool on_gpu, const std::string& why_not) {
    gpu_now = on_gpu;
    gpu_why_not = why_not;
    if (!on_gpu && renderer != "software" && !why_not.empty()) {
        Notice("Drawn in software: " + why_not, true);
    }
}

// ---------------------------------------------------------------------------------------------
// What was pressed

Request App::Update(const Input& in, float dt) {
    // (the effect for what this changes, once the outermost Update is done: inner ones are this one's own work)
    struct Watch {
        App& app;
        const Input& in;
        SoundState before;
        ~Watch() {
            if (--app.update_depth == 0) {
                app.SoundsFor(before, in);
            }
        }
    } watch{*this, in, update_depth == 0 ? SoundNow() : SoundState{}};
    ++update_depth;
    if (update_depth == 1 && !styles.empty() && !CurStyle().music_per_game.empty()) {
        // (a style with each game's own music: changed once the selection has stayed a moment)
        const std::string now = Selected() ? Selected()->path : std::string{};
        music_wait = now == music_for ? 0.0f : music_wait + dt;
        if (music_wait > 0.6f) {
            music_wait = 0.0f;
            ApplySound();
        }
    }
    return UpdateInner(in, dt);
}

Request App::UpdateInner(const Input& in, float dt) {
    time += dt;
    last_dt = dt;
    // the pointer: shown while it is used, hidden after a while still or when the pad is used
    if (in.pointer && (in.px != pointer_x || in.py != pointer_y || in.click || in.right_click || in.wheel)) {
        pointer_on = true;
        pointer_idle = 0.0f;
        pointer_x = in.px, pointer_y = in.py;
    } else if (pointer_on) {
        pointer_idle += dt;
        if (!in.pointer || pointer_idle > 8.0f || in.a || in.left || in.right || in.up || in.down) {
            pointer_on = false;
        }
    }
    if (ask != Ask::None && pointer_on && (in.click || in.right_click)) {
        // (a question: a click answers on its buttons only; the other button is B)
        Input as;
        as.b = in.right_click;
        if (!as.b && !AnswerAt(pointer_x, pointer_y, as)) {
            return {};
        }
        return Update(as, 0.0f);
    }
    if (in.touch || touch_was) {
        if (Request r = UpdateTouch(in); r.kind != Request::Kind::None) {
            return r;
        }
        if (in.touch || !touch_was) {
            // (a finger on the screen: nothing else this frame)
        }
    }
    if (mode != Mode::Shelf && pointer_on && (in.click || in.right_click || in.wheel)) {
        // (on the screens over the shelf: a click is A, the other button B, the wheel up and down)
        Input as = in;
        as.a = in.click;
        as.b = in.right_click;
        as.up = in.wheel > 0;
        as.down = in.wheel < 0;
        as.click = as.right_click = false;
        as.wheel = 0;
        return Update(as, 0.0f);
    }
    const float ease = std::min(1.0f, dt * 11.0f);
    if (!ShelfLoops() && lap != 0) {
        // (no longer endless: back to the games' own places, at once)
        lap = 0;
        position = static_cast<float>(selected);
    }
    const float target = static_cast<float>(selected + lap * static_cast<int>(games.size()));
    position += (target - position) * ease;
    if (Arranged() && !slots.empty()) {
        const int pp = CurStyle().arrange_columns * CurStyle().arrange_rows;
        page_pos += (static_cast<float>(slot_sel / pp) - page_pos) * std::min(1.0f, dt * 8.0f);
    }
    flip += ((flipped ? 1.0f : 0.0f) - flip) * std::min(1.0f, dt * 9.0f);
    if (notice_left > 0.0f) {
        notice_left -= dt;
    }
    if (Covers::TakeChanged()) {
        Covers::Reset();
        Notice(Covers::Status());
    }
    PollUsbScan();
    if (!copy_to.empty()) {
        FinishCopy(); // (the frame that says "copying" has been shown)
        return {};
    }
    if (health_pending) {
        FinishHealthCheck(); // (the frame that says "checking" has been shown)
        return {};
    }
    if (layered_pending) {
        DoLayeredStart(); // (the frame that says "putting it in place" has been shown)
        return {};
    }
    if (source_pending) {
        FinishSource(); // (the frame that says "reading" has been shown)
        return {};
    }
    if (mode == Mode::Unpack && ask == Ask::None) {
        UpdateUnpack(in);
        return {};
    }
    if (mode == Mode::Cutting && ask == Ask::None) {
        UpdateCutting(in);
        return {};
    }
    if (ask != Ask::None) {
        if (mode == Mode::Unpack) {
            const Extract::Progress p = Extract::Look();
            if (p.finished) { // (it ended while the question was up)
                ask = Ask::None;
                FinishUnpack(p);
                return {};
            }
        }
        return UpdateAsk(in);
    }
    if (source_usb && !usb_scanning && mode == Mode::Shelf && (usb_watch -= dt) <= 0.0f) {
        usb_watch = 0.5f;
        if (Platform::UsbChanged()) {
            Platform::UsbClose();
            usb_found.clear();
            usb_speed = {};
            Rescan();
            StartUsbScan();
            return {};
        }
    }
    switch (mode) {
    case Mode::Shelf:
        return UpdateShelf(in);
    case Mode::Sheet:
        UpdateSheet(in);
        break;
    case Mode::Advanced:
        UpdateAdvanced(in);
        break;
    case Mode::Saves:
        UpdateSaves(in);
        break;
    case Mode::Settings:
        UpdateSettings(in);
        break;
    case Mode::Picker:
        UpdatePicker(in);
        break;
    case Mode::Transfer:
        UpdateTransfer(in, dt);
        break;
    case Mode::LogViewer:
        UpdateLogViewer(in);
        break;
    case Mode::Health:
        UpdateHealth(in);
        break;
    case Mode::Unpack:
        break;
    case Mode::PickGame:
        UpdatePickGame(in);
        break;
    case Mode::PickFolder:
        UpdatePickFolder(in);
        break;
    case Mode::Dups:
        UpdateDups(in);
        break;
    case Mode::Files:
        UpdateFiles(in);
        break;
    case Mode::Cutting:
        break;
    case Mode::Styles:
        UpdateStyles(in);
        break;
    case Mode::Views:
        UpdateViews(in);
        break;
    case Mode::Place:
        UpdatePlace(in);
        break;
    }
    return {};
}

Request App::BuildLaunchRequest(const Game& game) const {
    // The room the loader keeps is the one setting it must be told as an argument: it
    // needs it before it can read a file.
    std::string room;
    if (!game.id.empty()) {
        const int mb = Number(Value(ReadSettings(game.Folder() + "/game.cfg"), "room"), 0);
        if (mb >= kRoomLow && mb <= kRoomHigh) {
            room = std::to_string(mb);
        }
    }
    return {Request::Kind::Launch, game.path, room};
}

Request App::UpdateShelf(const Input& in) {
    if (pointer_on) {
        if (Request r = UpdatePointer(in); r.kind != Request::Kind::None || in.click || in.right_click || in.wheel) {
            return r;
        }
    }
    if (in.lstick) {
        StepView(1);
        return {};
    }
    if (in.l || in.r) {
        StepStyle(in.r ? 1 : -1); // (L and R: the styles, always)
        Notice(std::string{"Style: "} + CurStyle().name);
        return {};
    }
    if (focus_buttons) {
        return UpdateButtonFocus(in);
    }
    if (in.b && carry < 0 && !open_group.empty()) {
        // out of the folder, back to the view's top with the folder selected
        const std::string was = "folder:" + open_group;
        open_group.clear();
        BuildView(was);
        return {};
    }
    const int count = static_cast<int>(games.size());
    const int dx = in.left ? -1 : in.right ? 1 : 0, dy = in.up ? -1 : in.down ? 1 : 0;
    if (count == 0) {
        if (dx || dy) {
            FocusTowards(dx, dy);
        }
        return {};
    }
    const int was_selected = selected, was_lap = lap, was_slot = slot_sel;
    if (Arranged() && carry < 0 && (in.x || in.y)) {
        const std::string act = in.x ? CurStyle().key_x : CurStyle().key_y;
        if (slots[slot_sel] >= 0) {
            return DoAction(act);
        }
    }
    if (Arranged()) {
        if (Request r = UpdateArranged(in); r.kind != Request::Kind::None) {
            return r;
        }
    } else {
        // (a grid style: up and down a row; a vertical one: up and down the list; a shelf from side to side: left and right)
        const std::string nav = styles.empty() ? std::string{"line"} : CurStyle().navigation;
        const int columns = styles.empty() ? 1 : std::max(1, CurStyle().columns);
        if (nav == "grid" && dy) {
            const int to = selected + dy * columns;
            if (to >= 0 && to < count) {
                selected = to;
                flipped = false;
            } else if (dy > 0 && selected / columns < (count - 1) / columns) {
                selected = count - 1; // (the last row, shorter: its last game)
                flipped = false;
            }
        } else if (nav == "vertical" && dy) {
            if (dy < 0 && selected > 0) {
                --selected;
            } else if (dy > 0 && selected < count - 1) {
                ++selected;
            }
            flipped = false;
        }
        if (dx < 0 && selected > 0) {
            --selected;
            flipped = false;
        } else if (dx < 0 && ShelfLoops()) {
            selected = count - 1; // (endless: the last game comes next, on the left)
            --lap;
            flipped = false;
        }
        if (dx > 0 && selected < count - 1) {
            ++selected;
            flipped = false;
        } else if (dx > 0 && ShelfLoops()) {
            selected = 0;
            ++lap;
            flipped = false;
        }
        // ZL and ZR: several at once (a page of a grid, a screenful of a list); X and Y: the next or previous first letter
        if (in.zl || in.zr) {
            const int page = nav == "grid" ? columns * 3 : nav == "vertical" ? 6 : 5;
            Jump(in.zr ? page : -page);
        }
        if (in.x || in.y) {
            const std::string act = styles.empty() ? std::string{in.x ? "start_settings" : "options"}
                                                   : (in.x ? CurStyle().key_x : CurStyle().key_y);
            return DoAction(act);
        }
        if (in.a) {
            return StartGame(games[selected]);
        }
    }
    // a way the games go no further: to the buttons drawn that way. Up and down only, unless the style has buttons at its sides:
    // held left or right, the games stay left and right
    const int fdx = !styles.empty() && CurStyle().focus_sides ? dx : 0;
    if ((fdx || dy) && selected == was_selected && lap == was_lap && slot_sel == was_slot) {
        FocusTowards(fdx, dy);
    }
    return {};
}

void App::Jump(int n, int letter) {
    const int count = static_cast<int>(games.size());
    if (count == 0) {
        return;
    }
    if (Arranged() && !slots.empty()) {
        // (a page of places, either way)
        const int pp = CurStyle().arrange_columns * CurStyle().arrange_rows;
        const int pages = static_cast<int>(slots.size()) / pp;
        const int page = std::clamp(slot_sel / pp + (n > 0 ? 1 : n < 0 ? -1 : 0), 0, pages - 1);
        slot_sel = page * pp + slot_sel % pp;
        if (slots[slot_sel] >= 0) {
            selected = slots[slot_sel];
        }
        return;
    }
    int to = selected;
    if (letter) {
        const auto first = [&](int k) {
            const std::string& t = games[k].title;
            return t.empty() ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
        };
        const char now = first(selected);
        for (int step = 1; step < count; ++step) {
            const int k = ((selected + letter * step) % count + count) % count;
            if (first(k) != now) {
                to = k;
                if (letter < 0) { // (to the first game of that letter)
                    while (first(((to - 1) % count + count) % count) == first(k) && ((to - 1 + count) % count) != selected) {
                        to = ((to - 1) % count + count) % count;
                    }
                }
                break;
            }
        }
    } else if (ShelfLoops()) {
        const int target = selected + lap * count + n;
        to = ((target % count) + count) % count;
        lap = (target - to) / count;
    } else {
        to = std::clamp(selected + n, 0, count - 1);
    }
    selected = to;
    flipped = false;
}

bool App::Focused(float cx, float cy) const {
    return focus_buttons && std::abs(cx - focus_cx) < 3.0f && std::abs(cy - focus_cy) < 3.0f;
}

namespace {
/// The best of `hits` from (x, y) towards (dx, dy): ahead of it that way, the nearest, straight ahead counting most.
template <typename Hits, typename Keep>
int Nearest(const Hits& hits, float x, float y, int dx, int dy, Keep keep) {
    int best = -1;
    float best_score = 1e30f;
    for (std::size_t k = 0; k < hits.size(); ++k) {
        if (!keep(hits[k])) {
            continue;
        }
        const float cx = (hits[k].x0 + hits[k].x1) / 2, cy = (hits[k].y0 + hits[k].y1) / 2;
        const float ahead = dx ? (cx - x) * dx : (cy - y) * dy;
        const float side = dx ? std::abs(cy - y) : std::abs(cx - x);
        if (ahead < 6.0f) {
            continue;
        }
        const float score = ahead + side * 2.2f;
        if (score < best_score) {
            best_score = score;
            best = static_cast<int>(k);
        }
    }
    return best;
}
} // namespace

bool App::FocusTowards(int dx, int dy) {
    // (from the selected game where it was drawn, else the middle of the screen)
    float x = 640.0f, y = 360.0f;
    const int chosen = Arranged() ? -1 : selected + lap * static_cast<int>(games.size());
    for (const Hit& h : hits) {
        if ((Arranged() && h.slot == slot_sel && h.slot >= 0) || (!Arranged() && h.place == chosen && h.action.empty())) {
            x = (h.x0 + h.x1) / 2, y = (h.y0 + h.y1) / 2;
        }
    }
    const int k = Nearest(hits, x, y, dx, dy, [](const Hit& h) { return !h.action.empty(); });
    if (k < 0) {
        return false;
    }
    focus_buttons = true;
    focus_action = hits[k].action;
    focus_cx = (hits[k].x0 + hits[k].x1) / 2, focus_cy = (hits[k].y0 + hits[k].y1) / 2;
    return true;
}

Request App::UpdateButtonFocus(const Input& in) {
    // (a button no longer drawn there: back to the games)
    const bool there = std::any_of(hits.begin(), hits.end(), [&](const Hit& h) {
        return !h.action.empty() && std::abs((h.x0 + h.x1) / 2 - focus_cx) < 3.0f && std::abs((h.y0 + h.y1) / 2 - focus_cy) < 3.0f;
    });
    if (!there && !hits.empty()) {
        focus_buttons = false;
        return {};
    }
    if (in.b) {
        focus_buttons = false;
        return {};
    }
    if (in.a) {
        for (const Hit& h : hits) {
            if (h.action == focus_action && std::abs((h.x0 + h.x1) / 2 - focus_cx) < 3.0f && std::abs((h.y0 + h.y1) / 2 - focus_cy) < 3.0f) {
                Pressed(h.x0, h.y0, h.x1, h.y1);
            }
        }
        return DoAction(focus_action);
    }
    const int dx = in.left ? -1 : in.right ? 1 : 0, dy = in.up ? -1 : in.down ? 1 : 0;
    if (!dx && !dy) {
        return {};
    }
    const int k = Nearest(hits, focus_cx, focus_cy, dx, dy, [](const Hit& h) { return !h.action.empty() || h.place >= 0 || h.slot >= 0; });
    if (k < 0) {
        return {};
    }
    if (hits[k].action.empty()) {
        focus_buttons = false; // (onto a game: it is selected)
        SelectHit(hits[k]);
    } else {
        focus_action = hits[k].action;
        focus_cx = (hits[k].x0 + hits[k].x1) / 2, focus_cy = (hits[k].y0 + hits[k].y1) / 2;
    }
    return {};
}

void App::SelectHit(const Hit& h) {
    const int count = static_cast<int>(games.size());
    if (Arranged() && h.slot >= 0 && h.slot < static_cast<int>(slots.size())) {
        slot_sel = h.slot;
        if (slots[slot_sel] >= 0 && carry < 0) {
            selected = slots[slot_sel];
            position = static_cast<float>(selected);
        }
        return;
    }
    if (h.place < 0 || count == 0) {
        return;
    }
    // (a place round an endless shelf: its game, and the lap it is on)
    const int game = ((h.place % count) + count) % count;
    lap = (h.place - game) / count;
    selected = game;
    flipped = false;
}

bool App::AnswerAt(int x, int y, Input& as) {
    for (const AskHit& h : ask_hits) {
        if (x >= h.x0 && x < h.x1 && y >= h.y0 && y < h.y1) {
            as.a = h.key == 'a';
            as.x = h.key == 'x';
            as.b = h.key == 'b';
            Pressed(static_cast<float>(h.x0), static_cast<float>(h.y0), static_cast<float>(h.x1), static_cast<float>(h.y1));
            return true;
        }
    }
    return false;
}

Request App::UpdateTouch(const Input& in) {
    // a finger: a tap is a click where it touched; a slide from side to side moves the games, up and down a list or a grid
    if (in.touch) {
        if (!touch_was) {
            touch_x0 = in.tx, touch_y0 = in.ty;
            touch_time = 0.0f;
            touch_edge = 0.0f;
        }
        touch_x = in.tx, touch_y = in.ty;
        touch_time += last_dt;
        touch_was = true;
        if (mode == Mode::Shelf && ask == Ask::None && Arranged() && !slots.empty()) {
            const auto under = [&](int x, int y) -> const Hit* {
                for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
                    if (it->slot >= 0 && x >= it->x0 && x <= it->x1 && y >= it->y0 && y <= it->y1) {
                        return &*it;
                    }
                }
                return nullptr;
            };
            if (!touch_carry && carry < 0 && touch_time > 0.5f && std::abs(touch_x - touch_x0) < 24 && std::abs(touch_y - touch_y0) < 24) {
                // held half a second on a game, without moving: picked up
                if (const Hit* h = under(touch_x0, touch_y0); h && h->slot < static_cast<int>(slots.size()) && slots[h->slot] >= 0) {
                    slot_sel = h->slot;
                    selected = slots[slot_sel];
                    carry = slot_sel;
                    touch_carry = true;
                    Pressed(h->x0, h->y0, h->x1, h->y1);
                }
            }
            if (touch_carry) {
                // the place under the finger is where it would go; held at a side of the screen, the page turns
                if (const Hit* h = under(touch_x, touch_y); h && h->slot < static_cast<int>(slots.size())) {
                    slot_sel = h->slot;
                }
                const int side = touch_x < 48 ? -1 : touch_x > 1280 - 48 ? 1 : 0;
                touch_edge = side ? touch_edge + last_dt : 0.0f;
                if (side && touch_edge > 0.7f) {
                    touch_edge = 0.0f;
                    Jump(side);
                }
            }
        }
        return {};
    }
    if (!touch_was) {
        return {};
    }
    touch_was = false;
    if (touch_carry) {
        // let go: put down where it is (on a folder: in it), as A does
        touch_carry = false;
        if (carry >= 0 && Arranged()) {
            Input drop;
            drop.a = true;
            return UpdateArranged(drop);
        }
        return {};
    }
    const int mx = touch_x - touch_x0, my = touch_y - touch_y0;
    if (std::abs(mx) < 24 && std::abs(my) < 24) {
        if (ask != Ask::None) {
            // (a question: a tap answers on its buttons only)
            Input as;
            return AnswerAt(touch_x, touch_y, as) ? Update(as, 0.0f) : Request{};
        }
        if (mode != Mode::Shelf) {
            Input tap;
            tap.a = true;
            return Update(tap, 0.0f);
        }
        pointer_x = touch_x, pointer_y = touch_y;
        Input click;
        click.click = true;
        focus_buttons = false;
        const bool was = pointer_on;
        pointer_on = true;
        Request r = UpdatePointer(click);
        pointer_on = was;
        return r;
    }
    const std::string nav = styles.empty() ? std::string{"line"} : CurStyle().navigation;
    if (mode != Mode::Shelf || nav == "vertical" || nav == "grid" || Arranged()) {
        Input step;
        if (std::abs(my) > std::abs(mx)) {
            step.up = my > 0, step.down = my < 0; // (the finger pulls the list)
        } else {
            step.left = mx > 0, step.right = mx < 0;
        }
        const int n = std::max(1, std::abs(std::abs(my) > std::abs(mx) ? my : mx) / 90);
        for (int k = 0; k < n; ++k) {
            if (mode == Mode::Shelf && Arranged() && !step.up && !step.down) {
                Jump(step.right ? 1 : -1); // (a page of an arranged style)
                break;
            }
            Update(step, 0.0f);
        }
        return {};
    }
    Jump(-mx / 110); // (the shelf follows the finger)
    return {};
}

void App::OpenDump() {
    Extract::CardFacts facts;
    std::string error;
    if (!Extract::CardLook(facts, error)) {
        PutQuestion(Ask::Told, "No game card to back up", "It can't be: " + error + ".", "OK", "Back", true);
        return;
    }
    // its game's name, when the console's keys can read it (the largest game of a card that has several)
    const bool keys = Exists(kKeys);
    std::string name;
    unpack_want = 0;
    unpack_games = 1;
    if (keys) {
        std::vector<Extract::Title> found;
        if (Extract::Games(Extract::kCard, OnCard(kKeys), found, error) && !found.empty()) {
            const Extract::Title* most = &found[0];
            for (const Extract::Title& t : found) {
                most = t.size > most->size ? &t : most;
            }
            name = most->name;
            unpack_games = static_cast<int>(found.size());
            unpack_want = most->title;
        }
    }
    unpacking = Game{};
    unpacking.title = name.empty() ? "Game card" : name;
    unpacking.form = Game::Form::Nsp;
    unpacking.size = facts.size;
    const std::uint64_t free = Extract::FreeSpace(OnCard("/"));
    PutQuestion(Ask::Dump, "Back up the game card?",
                "The card is read as it is (nothing is written to it): " + HumanSize(facts.size) + " of data, " + HumanSize(free) +
                    " free on the SD card. As an XCI file, the whole card is kept and can be unpacked later; as a LayeredFS folder, " +
                    (keys ? std::string{"its game is unpacked straight from the card, with the console's keys"} +
                                (unpack_games > 1 ? " (the largest of its " + std::to_string(unpack_games) + " games)" : "")
                          : std::string{"the console's keys are needed, in "} + kKeys) +
                    ". It goes in the games' folder. Keep it for yourself: a game's backup is only for the console that owns the card.",
                "XCI file", "Back");
    if (keys) {
        ask_x = "LayeredFS folder";
    }
}

void App::BeginDump(bool layered) {
    const std::string name = FolderNameFor(unpacking.title, "Game card", games_folder);
    std::string into = games_folder + "/" + name + (layered ? "" : ".xci");
    if (Exists(into)) {
        into = games_folder + "/" + name + " [" + std::to_string(static_cast<long long>(time * 1000)) + "]" + (layered ? "" : ".xci");
    }
    const std::uint64_t need = unpacking.size + (64ull << 20);
    const std::uint64_t free = Extract::FreeSpace(OnCard("/"));
    if (free && free < need) {
        Extract::CardDone();
        PutQuestion(Ask::Told, "Not enough room on the SD card",
                    "The backup needs about " + HumanSize(unpacking.size) + ", and " + HumanSize(free) + " is free.", "OK", "Back", true);
        return;
    }
    unpack_into = into;
    std::string error;
    const bool ok = layered ? Extract::StartNsp(Extract::kCard, std::string{}, OnCard(kKeys), OnCard(into), unpack_want, error)
                            : Extract::StartXci(OnCard(into), error);
    if (!ok) {
        Extract::CardDone();
        Notice("The card can't be backed up: " + error, true);
        return;
    }
    dumping = true;
    dump_xci = !layered;
    Platform::KeepAwake(true);
    unpack_since = time;
    mode = Mode::Unpack;
}

// ---------------------------------------------------------------------------------------------
// Starting a game

bool App::StartsLayered(const Game& game) const {
    if (game.form != Game::Form::Nup && !NupDup(game)) {
        return true;
    }
    const std::string said = game.id.empty() ? std::string{} : Value(ReadSettings(game.Folder() + "/game.cfg"), "start");
    return said.empty() ? start_layered : said == "layered";
}

Request App::StartGame(Game& game) {
    if (game.form == Game::Form::Group) {
        open_group = game.title; // (a folder: opened)
        BuildView();
        return {};
    }
    if (game.form == Game::Form::Homebrew) {
        Finish();
        return {Request::Kind::Homebrew, game.path, {}};
    }
    if (!game.error.empty()) {
        Notice("This can't be started: " + game.error, true);
        return {};
    }
    if (game.form == Game::Form::Folder) {
        // a game folder with its NUP file still here: the game loader runs the NUP where LayeredFS isn't to be used
        if (const Game* nup = NupDup(game); nup && (!StartsLayered(game) || !lfs.usable)) {
            Game copy = *nup;
            return StartGame(copy);
        }
        // the same game's file besides the folder: deleted to keep room, if the user says so (asked until it is kept)
        if (lfs.usable && !game.dups.empty() && Value(ReadSettings(game.Folder() + "/game.cfg"), "keep_file") != "on") {
            std::uint64_t size = 0;
            std::string names;
            for (const Game& d : game.dups) {
                size += d.size;
                names += (names.empty() ? "" : ", ") + d.path + (d.update.empty() ? "" : " (and " + d.update + ")");
            }
            PutQuestion(Ask::DeleteDups, "This game is on the card twice",
                        "Its files for LayeredFS are in " + game.path + "/, and the same game is also here as " + names + " (" + HumanSize(size) +
                            "), which LayeredFS doesn't need. Delete that file to keep room? Its saves and settings stay.",
                        "Delete it and start", "Back");
            ask_x = "Keep it and start";
            return {};
        }
    }
    if (StartsLayered(game)) {
        if (!lfs.usable) {
            if (game.form != Game::Form::Nup) {
                PutQuestion(Ask::Told, "This kaiHEN can't start it",
                            "This game starts through kaiHEN's LayeredFS only, which needs kaiHEN 20261128.1 or later. " + lfs.why, "OK", "Back",
                            true);
                return {};
            }
            Notice("This kaiHEN has no LayeredFS: started with the game loader");
        } else if (game.form == Game::Form::Folder) {
            Launch(game);
            return {};
        } else {
            AskUnpack(game);
            return {};
        }
    }
    // the game loader, as before
    if (!Exists(kGameNro)) {
        Notice(std::string{"The game loader isn't on the card: "} + kGameNro, true);
        return {};
    }
    const Nup::HealthReport report = Nup::CheckHealth(NupPartsOf(game));
    Request req = BuildLaunchRequest(game);
    // (Asked only for a file that looks broken. What the check merely warns of, a large packed file or parts of
    // unequal sizes, the loader reads as any other: those are said on the "Check file" screen, not at every start.)
    if (report.status != Nup::HealthStatus::Error) {
        Finish();
        return req;
    }
    pending_launch = std::move(req);
    const std::string title = report.status == Nup::HealthStatus::Error ? "This NUP file looks incomplete" : report.summary;
    std::string body = !report.issues.empty() ? report.issues.front() : report.summary;
    if (!report.advice.empty()) {
        body += " " + report.advice;
    }
    PutQuestion(Ask::LaunchWarning, title, body, "Launch anyway", "Back", true);
    return {};
}

Platform::LayeredStart App::LayeredFor(const Game& game) const {
    const Settings cfg = ReadSettings(game.Folder() + "/game.cfg");
    Platform::LayeredStart s;
    s.home = OnCard(game.path);
    s.data = OnCard(game.Folder());
    s.saves = OnCard(LayeredSlotFolder(game, Value(cfg, "save")));
    if (Value(cfg, "mods") != "off") {
        const std::string set = Value(cfg, "modset");
        s.mods = OnCard(game.Folder() + (set.empty() ? "/mods" : "/modsets/" + set));
        // (mods checked one by one: those, each a folder of modsets/, in the order of their names; a later one's file is the one
        // used when two have it. lfs_run.c takes them with a newline between them)
        const std::vector<std::string> checked = mods_checked(Value(cfg, "modson"));
        if (!checked.empty()) {
            std::string all;
            for (const std::string& name : ModSets(game)) {
                if (std::find(checked.begin(), checked.end(), name) != checked.end()) {
                    all += (all.empty() ? "" : "\n") + OnCard(game.Folder() + "/modsets/" + name);
                }
            }
            if (!all.empty()) {
                s.mods = all;
            }
        }
    }
    s.name = game.title;
    s.title = game.title_id;
    s.kind = game.kind ? game.kind : 1;
    s.aspace = game.aspace;
    s.save = game.save_size;
    s.journal = game.journal_size;
    const std::string donor = Value(cfg, "donor");
    s.mode = donor == "current" ? 1 : donor == "random" ? 2 : donor.size() == 16 ? 3 : 0;
    s.chosen = s.mode == 3 ? std::strtoull(donor.c_str(), nullptr, 16) : 0;
    s.self = Value(cfg, "self") != "off";
    const std::string whole = Value(cfg, "whole");
    s.whole = whole.empty() ? whole_romfs : whole == "on";
    // (in place of itself: the console's saves, unless a slot was chosen for that; game.cfg's selfsave, the slot's name)
    if (const std::string self_save = Value(cfg, "selfsave"); !self_save.empty()) {
        s.self_saves = OnCard(LayeredSlotFolder(game, self_save));
    }
    s.card_save = CardSave(game);
    s.ngc = Value(cfg, "ngc") != "off";
    s.standin = standin_on(Value(cfg, "standin"), s.kind);  // (the game's options: Service stand-in)
    s.sdsaves = s.standin && Value(cfg, "sdsaves") != "off";  // (Saves on the card: done by the stand-in)
    s.gpu_mb = static_cast<unsigned>(GpuForced(Value(cfg, "gpu")));  // (the game's options: Graphics memory)
    s.usb_image = game.usb_image, s.usb_code = game.usb_code;
    s.net_host = game.net_host;
    return s;
}

std::uint64_t App::CardSave(const Game& game) const {
    std::uint64_t most = 0;
    std::vector<std::string> slots{"default"};
    const std::vector<std::string> more = SlotNames(game);
    slots.insert(slots.end(), more.begin(), more.end());
    for (const std::string& slot : slots) {
        const std::string folder = LayeredSlotFolder(game, slot);
        for (const std::string& user : ListFolders(folder)) {
            if (user.size() == 32) { // (a user's folder)
                most = std::max(most, TreeSize(folder + "/" + user));
            }
        }
    }
    if (!game.Nx2Layered()) {
        // (the game loader's saves of it, one for all users: the same game's files)
        std::vector<std::string> loader{"default"};
        const std::vector<std::string> named = SaveSlots(game);
        loader.insert(loader.end(), named.begin(), named.end());
        for (const std::string& slot : loader) {
            most = std::max(most, TreeSize(SlotFolder(game, slot)));
        }
    }
    return most;
}

bool App::AskUsbSpeed(const Game& game) {
    const bool switch2 = IsSwitch2(game);
    const int level = UsbSpeedLevel(usb_speed.row, switch2);
    if (level == 0) {
        return false;
    }
    const std::string link = UsbLinkName(usb_speed.packet);
    const std::string read = "This USB drive read at " + SpeedText(usb_speed.row) + (link.empty() ? "" : " (a " + link + " link)") + ". ";
    usb_ask_path = game.path;
    usb_ask_prestart = prestart_passed;
    if (level == 3) {
        PutQuestion(Ask::UsbSpeed, "This USB drive is too slow for games",
                    read + "Under " + SpeedText(kUsbTooSlow) + " a game takes minutes at every loading screen, its sound and video "
                           "stop, and it may freeze or close with an error" +
                        (switch2 ? ", a Switch 2 game most of all" : "") +
                        ". Use a faster drive (a USB 3 one, if the port takes it) or keep the game on the SD card.",
                    "", "Back", true);
        ask_x = "Start it all the same";
    } else if (switch2 && level == 2) {
        PutQuestion(Ask::UsbSpeed, "A Switch 2 game from a slow USB drive",
                    read + "Switch 2 games are made for storage that reads hundreds of MB/s (the console's own, a microSD Express "
                           "card): from this drive expect long loading screens and pauses, and the game may freeze or close with "
                           "an error. Games of the first Switch are the ones advised from a USB drive. Start it all the same?",
                    "Start it", "Back", true);
    } else if (switch2) {
        PutQuestion(Ask::UsbSpeed, "A Switch 2 game from a USB drive",
                    read + "That is less than the storage Switch 2 games are made for: its loading screens may take longer, and it "
                           "may pause now and then. Start it?",
                    "Start it", "Back");
    } else {
        PutQuestion(Ask::UsbSpeed, "This USB drive is slow",
                    read + "Games of the first Switch load as from their own card from " + SpeedText(kUsbSwitch1Fine) +
                        " on: from this drive loading takes longer, and video or music may pause. Start it?",
                    "Start it", "Back");
    }
    return true;
}

bool App::AskPcSpeed(const Game& game) {
    const bool switch2 = IsSwitch2(game);
    const int level = UsbSpeedLevel(usb_speed.row, switch2);
    if (level == 0 && !pc_wifi) {
        return false;
    }
    const std::string how = pc_wifi ? " over Wi-Fi" : " over the cable";
    const std::string read = usb_speed.row > 0 ? "The PC served this console at " + SpeedText(usb_speed.row) + how + ". "
                                               : "The console reaches the PC" + how + ". ";
    usb_ask_path = game.path;
    usb_ask_prestart = prestart_passed;
    if (level == 3) {
        PutQuestion(Ask::UsbSpeed, "The PC serves too slowly for games",
                    read + "Under " + SpeedText(kUsbTooSlow) + " a game takes minutes at every loading screen, its sound and video "
                           "stop, and it may freeze or close with an error" +
                        (switch2 ? ", a Switch 2 game most of all" : "") + ". " +
                        (pc_wifi ? "Bring the console nearer the router, or better, use a network cable to the PC."
                                 : "See that the cable and the PC's port are of a gigabit network, and that the PC isn't busy."),
                    "", "Back", true);
        ask_x = "Start it all the same";
    } else if (pc_wifi) {
        PutQuestion(Ask::UsbSpeed, switch2 ? "A Switch 2 game from a PC over Wi-Fi" : "A game from a PC over Wi-Fi",
                    read + "Over Wi-Fi the speed goes up and down, and a signal lost for more than a few seconds makes the game's "
                           "reads fail: it may freeze or close with an error, and what wasn't saved is lost. The PC must stay on "
                           "and serving all the while. The console is also on a network that reaches the internet as it plays. " +
                        (switch2 ? "Switch 2 games read far more than those of the first Switch, so they are the most at risk. " : "") +
                        "A network cable to the PC is what is advised. Start it all the same?",
                    "Start it", "Back", true);
    } else if (switch2 && level == 2) {
        PutQuestion(Ask::UsbSpeed, "A Switch 2 game from a PC",
                    read + "Switch 2 games are made for storage that reads hundreds of MB/s (the console's own, a microSD Express "
                           "card): from this PC expect long loading screens and pauses, and the game may freeze or close with an "
                           "error. The PC must stay on and serving all the while. Start it all the same?",
                    "Start it", "Back", true);
    } else if (switch2) {
        PutQuestion(Ask::UsbSpeed, "A Switch 2 game from a PC",
                    read + "That is less than the storage Switch 2 games are made for: its loading screens may take longer, and it "
                           "may pause now and then. Start it?",
                    "Start it", "Back");
    } else {
        PutQuestion(Ask::UsbSpeed, "The PC serves slowly",
                    read + "Games of the first Switch load as from their own card from " + SpeedText(kUsbSwitch1Fine) +
                        " on: from this PC loading takes longer, and video or music may pause. Start it?",
                    "Start it", "Back");
    }
    return true;
}

void App::UsbSpeedAccepted() {
    for (Game& game : games) {
        if (game.path == usb_ask_path) {
            usb_speed_passed = true;
            prestart_passed = usb_ask_prestart;
            Launch(game);
            usb_speed_passed = false;
            prestart_passed = false;
            return;
        }
    }
}

void App::Launch(Game& game) {
    const bool shown = Value(ReadSettings(game.Folder() + "/game.cfg"), "prestart") != "off";
    if (shown && !prestart_passed) {
        OpenPrestart();
        return;
    }
    if (game.OnUsb()) {
        if (usb_scanning) {
            Notice(game.net_host.empty() ? "The USB drive is still being read: try again in a moment"
                                         : "The PC's games are still being read: try again in a moment", true);
            return;
        }
        if (!usb_speed_passed && (game.net_host.empty() ? AskUsbSpeed(game) : AskPcSpeed(game))) {
            return; // (asked first: Ask::UsbSpeed)
        }
    }
    layered_start = LayeredFor(game);
    // (passed the screen: what it said of the title's save was seen, and Start pressed all the same)
    layered_start.warned = prestart_passed && preview.small != 0;
    layered_start.svc_ok = prestart_passed && !preview.services.empty();
    prestart_passed = false;
    layered_pending = true;
    busy = "Putting the game in place...";
}

void App::OpenPrestart() {
    OpenSheet();
    sheet_layered = true;
    sheet_cursor = 0;
    RefreshPreview();
    // (the focus on the Start button, the last row)
    const int n = static_cast<int>(SheetRows().size());
    sheet_cursor = n > 0 ? n - 1 : 0;
}

void App::RefreshPreview() {
    preview = {};
    if (const Game* game = Selected(); game && lfs.usable) {
        preview = Platform::PreviewLayered(LayeredFor(*game));
    }
}

void App::PrestartStart() {
    Game* game = Selected();
    if (!game) {
        return;
    }
    mode = Mode::Shelf;
    sheet_layered = false;
    if (preview.ok && preview.bits_unknown && game->form == Game::Form::Folder) {
        // (a 32-bit game over a title whose kind can't be read: said on the screen in yellow, now the red question, as
        // nx2-layered asks it)
        layered_start = LayeredFor(*game);
        layered_start.warned = preview.small != 0;
        layered_start.svc_ok = !preview.services.empty();
        PutQuestion(Ask::BitsSure, "Start it anyway? It will most likely fail", kBitsSure, "", "No, choose another title", true);
        ask_x = "Yes, start it all the same";
        return;
    }
    prestart_passed = true;
    StartGame(*game);
    prestart_passed = false; // (used, or not needed: a file to unpack first, a question)
}

void App::DoLayeredStart() {
    layered_pending = false;
    if (!layered_start.usb_image.empty()) {
        StopUsbScan(); // (the start itself opens the drive, on this thread)
    }
    std::string said;
    if (enlarge_pending) {
        enlarge_pending = false;
        const bool ok = Platform::EnlargeSave(said);
        busy.clear();
        const bool on_screen = mode == Mode::Sheet && sheet_layered;
        if (on_screen) {
            RefreshPreview(); // (the screen before the start: what it says of the save, again)
        }
        PutQuestion(Ask::Told, ok ? "The title's save was enlarged" : "Not every save could be enlarged",
                    said + (ok ? (on_screen ? " + starts the game." : " A on the game starts it.") : ""), "OK", "Back", !ok);
        return;
    }
    const int rc = Platform::StartLayered(layered_start, said);
    busy.clear();
    if (rc == 0) {
        Finish();
        Platform::EndNow();
    }
    if (rc == 3) {
        // (nx2-layered's two questions: this note, then, if it goes on, the red one)
        PutQuestion(Ask::Bits, "Is that title a 32-bit game?", said + " Start it all the same?", "Start it all the same", "Back", true);
        ask_x = "Load settings";
        return;
    }
    if (rc == 5) {
        AskLeftGame(said);
        return;
    }
    if (rc == 4) {
        PutQuestion(Ask::Services, "The title doesn't allow some services", said + " Start it all the same?", "Start it all the same",
                    "Back", true);
        ask_x = "Load settings";
        return;
    }
    if (rc == 2) {
        PutQuestion(Ask::SmallSave, "The title's save is smaller", said + " Start it all the same?", "Start it", "Back", true);
        ask_x = "Enlarge its save";
    } else if (rc == 1) {
        PutQuestion(Ask::CardOut, "Start it from HOME", OneLine(said), "OK", "Back", false);
        ask_x = "Load settings";
    } else {
        PutQuestion(Ask::Told, "The game wasn't started", said, "OK", "Back", true);
    }
}

void App::AskUnpack(const Game& game) {
    const bool nsp = game.form == Game::Form::Nsp;
    if (nsp && !Exists(kKeys)) {
        PutQuestion(Ask::Told, "The console's keys are needed",
                    std::string{"An NSP file is opened with your console's own keys. Put them on the card as "} + kKeys +
                        " (Lockpick_RCM writes that file), and open this again. They are read on the console only.",
                    "OK", "Back", true);
        return;
    }
    std::uint64_t size = 0;
    std::string error;
    const bool card = game.card_dump;
    if (card && (unpacking.path != game.path || unpack_want == 0)) {
        // a game card's dump: which games it holds (a collection's has several), read with the keys
        std::vector<Extract::Title> found;
        if (!Extract::Games(OnCard(game.path), OnCard(kKeys), found, error)) {
            PutQuestion(Ask::Told, "This dump can't be read", "It " + error + ".", "OK", "Back", true);
            return;
        }
        unpacking = game;
        unpack_games = static_cast<int>(found.size());
        unpack_want = found.size() == 1 ? found[0].title : 0;
        if (found.size() > 1) {
            pick_games = std::move(found);
            pick_cursor = 0;
            mode = Mode::PickGame;
            return;
        }
        if (!found.empty() && !found[0].name.empty()) {
            unpacking.title = found[0].name;
        }
    } else if (!card) {
        unpack_want = 0;
        unpack_games = 1;
    }
    if (nsp) {
        size = game.size; // (about the game folder's size: an NSP's program and files; one compressed in it is checked as it is unpacked)
    } else if (!Extract::NupSize(NupPartsOf(game), size, error)) {
        Notice("This NUP file can't be unpacked: " + error, true);
        return;
    }
    const std::uint64_t free = Extract::FreeSpace(OnCard("/"));
    if (free && free < size + (64ull << 20)) {
        PutQuestion(Ask::Told, "Not enough room on the card",
                    "Unpacking this game needs " + HumanSize(size) + " on the card, and " + HumanSize(free) +
                        " is free. The file is deleted only after it is unpacked, so the room is needed besides it.",
                    "OK", "Back", true);
        return;
    }
    if (!card) {
        unpacking = game;
    }
    if (card_kind <= 0) {
        NoteCard(true);
    }
    const std::string in_parts =
        romfs_parts || (card_kind == 1 && size >= (4ull << 30))
            ? std::string{" Its files are written as romfs.bin/00, 01... in parts of 4 GB"} +
                  (romfs_parts ? " (Extraction says always)" : ", since this card (FAT32) takes no file of 4 GB or more") +
                  ": kaiHEN 20261201 or later reads them as one. Not tried on a FAT32 card yet."
            : std::string{};
    // (the same choice BeginUnpack's end makes: a dump of several games, or Extraction's "Keep the file")
    const bool keep = (card && unpack_games > 1) || unpack_keep;
    const std::string what = card ? "game card's dump"
                             : nsp ? (game.update.empty() ? "NSP file" : "NSP file and its update's")
                                   : "NUP file";
    const std::string after =
        keep ? (card && unpack_games > 1 ? what + " is kept (it holds other games)." : what + " is kept (Extraction says so).")
             : what + " is deleted, to keep room" + (nsp ? "" : " (its added content is unpacked too, beside the game)") +
                   " (Extraction can say to keep it).";
    PutQuestion(Ask::Unpack, "Unpack it for LayeredFS?",
                "Started through kaiHEN's LayeredFS, a game runs as on its own console, in place of a title installed on it. For that, "
                "this game is unpacked once into a folder of its own: " + HumanSize(size) + ", a few minutes. When it is whole, the " +
                    after + (nsp ? std::string{} : std::string{" Not unpacked, it starts with the game loader: its options can say so."}) +
                    in_parts,
                "Unpack", "Back");
}

void App::BeginUnpack() {
    std::string name = FolderNameFor(unpacking.title, unpacking.id.empty() ? std::string{"game"} : unpacking.id, games_folder);
    std::string into = games_folder + "/" + name;
    if (Exists(into)) {
        into += " [" + (unpacking.id.empty() ? std::to_string(static_cast<long long>(time * 1000)) : unpacking.id) + "]";
    }
    unpack_into = into;
    std::string error;
    const bool ok = unpacking.form == Game::Form::Nsp
                        ? Extract::StartNsp(OnCard(unpacking.path), unpacking.update.empty() ? std::string{} : OnCard(unpacking.update),
                                            OnCard(kKeys), OnCard(into), unpack_want, error)
                        : Extract::StartNup(NupPartsOf(unpacking), OnCard(into), error);
    if (!ok) {
        Notice("It can't be unpacked: " + error, true);
        return;
    }
    Platform::KeepAwake(true);
    unpack_since = time;
    mode = Mode::Unpack;
}

void App::UpdateUnpack(const Input& in) {
    const Extract::Progress p = Extract::Look();
    if (p.finished) {
        FinishUnpack(p);
        return;
    }
    if (in.b) {
        if (dumping) {
            PutQuestion(Ask::StopUnpack, "Stop the backup?", "What is copied so far is deleted; the game card is as it was.", "Stop", "Go on", true);
        } else {
            PutQuestion(Ask::StopUnpack, "Stop unpacking?", "What is unpacked so far is deleted, and the file stays as it is.", "Stop", "Go on", true);
        }
    }
}

void App::FinishUnpack(const Extract::Progress& p) {
    Platform::KeepAwake(false);
    Extract::Clear();
    mode = Mode::Shelf;
    if (dumping) {
        dumping = false;
        Extract::CardDone();
        unpack_want = 0;
        unpack_games = 1;
        if (!p.error.empty()) {
            PutQuestion(Ask::Told, "The card wasn't backed up", "It " + p.error + ".", "OK", "Back", true);
            return;
        }
        std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
        const std::string made = unpack_into;
        Rescan();
        for (std::size_t k = 0; k < games.size(); ++k) {
            if (games[k].path == made) {
                selected = static_cast<int>(k);
                position = static_cast<float>(selected);
                lap = 0;
            }
        }
        Notice(dump_xci ? "Backed up as an XCI file." : "Backed up and unpacked: A starts it through LayeredFS.");
        return;
    }
    if (!p.error.empty()) {
        PutQuestion(Ask::Told, "The game wasn't unpacked", "It " + p.error + ".", "OK", "Back", true);
        Rescan();
        if (files_return) {
            files_return = false;
            OpenFiles();
        }
        return;
    }
    // the container, deleted now that the folder is whole (an NSP's update with it); a game card's dump of several games is kept,
    // and every file when the extraction screen says so
    const bool keep = unpack_games > 1 || unpack_keep;
    bool removed = keep || RemoveGame(unpacking);
    if (!keep && !unpacking.update.empty()) {
        removed = RemoveWithParts(unpacking.update) && removed;
    }
    unpack_want = 0;
    unpack_games = 1;
    std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
    const std::string made = unpack_into;
    Rescan();
    for (std::size_t k = 0; k < games.size(); ++k) {
        if (games[k].path == made) {
            selected = static_cast<int>(k);
            position = static_cast<float>(selected);
            lap = 0;
        }
    }
    if (files_return) {
        files_return = false;
        OpenFiles();
    }
    Notice(removed ? (keep && unpack_games <= 1 ? "Unpacked; the file is kept. A starts it through LayeredFS." : "Unpacked. A starts it through LayeredFS.")
                   : "Unpacked; the file couldn't all be deleted: delete it by hand.",
           !removed);
}

void App::UpdatePickGame(const Input& in) {
    const int n = static_cast<int>(pick_games.size());
    if (in.b) {
        mode = Mode::Shelf;
        unpack_want = 0;
        return;
    }
    if (in.up && pick_cursor > 0) {
        --pick_cursor;
    }
    if (in.down && pick_cursor < n - 1) {
        ++pick_cursor;
    }
    if (in.a && pick_cursor < n) {
        const Extract::Title& t = pick_games[pick_cursor];
        unpack_want = t.title;
        Game game = unpacking;
        if (!t.name.empty()) {
            unpacking.title = t.name;
        }
        mode = Mode::Shelf;
        AskUnpack(game);
    }
}

void App::DrawPickGame(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 60, h = 560;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, unpacking, "Which game of this card?");
    std::vector<Row> rows;
    for (const Extract::Title& t : pick_games) {
        char id[20];
        std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(t.title));
        rows.push_back({t.name.empty() ? id : t.name, HumanSize(t.size), std::string{"Title "} + id});
    }
    DrawRows(c, x + 28, y + 96 + 12, w - 56, rows, pick_cursor, 7);
    DrawHints(c, {{"A", "Unpack this one"}, {"B", "Back"}});
}

// ---------------------------------------------------------------------------------------------
// A game left in a title's place with no record of it (a start found it where its own game was to go)

// The game folders of the card: the games folder's and nx2-layered's own (those with a direct.txt).
static std::vector<std::string> game_folders_of(const std::string& games_folder) {
    std::vector<std::string> out;
    for (const std::string& name : ListFolders(games_folder)) {
        out.push_back(games_folder + "/" + name);
    }
    for (const std::string& name : ListFolders("/nx2")) {
        if (!name.empty() && name[0] != '.' && Exists("/nx2/" + name + "/direct.txt")) {
            out.push_back("/nx2/" + name);
        }
    }
    return out;
}

void App::AskLeftGame(const std::string& said) {
    const Platform::LeftGame left = Platform::LeftInPlace();
    left_home.clear();
    if (!left.found) {
        PutQuestion(Ask::Told, "The game wasn't started", said, "OK", "Back", true);
        return;
    }
    // Whose it is: the folder its nx2.ini names, else the one folder of the card whose game has its id and lacks what was left.
    std::string home = left.home;
    if (home.empty() && left.title) {
        int found = 0;
        for (const std::string& folder : game_folders_of(games_folder)) {
            if (FolderGame(folder).title_id == left.title && Platform::LeftFits(folder)) {
                home = folder;
                ++found;
            }
        }
        if (found != 1) {
            home.clear();
        }
    }
    if (!home.empty() && Platform::LeftFits(home)) {
        left_home = home;
        PutQuestion(Ask::LeftGame, "Another game is in that title's place",
                    said + " It is the game of " + home + ": put it back there? Then start your game again.", "Put it back there", "Back",
                    true);
        ask_x = "Another folder";
    } else {
        PutQuestion(Ask::LeftGame, "Another game is in that title's place",
                    said + " Whose it is can't be told: choose the folder to put it back into (one without code and files, or a new "
                           "one). Then start your game again.",
                    "Choose a folder", "Back", true);
    }
}

void App::OpenPickFolder() {
    left_folders = game_folders_of(games_folder);
    left_fits.clear();
    for (const std::string& folder : left_folders) {
        left_fits.push_back(Platform::LeftFits(folder));
    }
    left_cursor = 0;
    mode = Mode::PickFolder;
}

void App::PutLeftBackTo(const std::string& card_path) {
    std::string said;
    const bool ok = Platform::PutLeftBack(card_path, said);
    mode = Mode::Shelf;
    Rescan();
    PutQuestion(Ask::Told, ok ? "The game was put back" : "The game wasn't put back", said + (ok ? " Now start your game again." : ""),
                "OK", "Back", !ok);
}

void App::UpdatePickFolder(const Input& in) {
    const int n = static_cast<int>(left_folders.size()) + 1;  // (the first row: a new folder)
    if (in.b) {
        mode = Mode::Shelf;
        return;
    }
    if (in.up && left_cursor > 0) {
        --left_cursor;
    }
    if (in.down && left_cursor < n - 1) {
        ++left_cursor;
    }
    if (!in.a) {
        return;
    }
    if (left_cursor == 0) {
        std::string name;
        if (!Platform::AskText("The new folder's name", "", name) || name.empty()) {
            return;
        }
        for (char& ch : name) {  // (what a folder's name can't have)
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
                ch = ' ';
            }
        }
        const std::string into = games_folder + "/" + name;
        if (Exists(into) || IsFolder(into)) {
            Notice("There is a folder of that name already: choose it in the list, or give another name", true);
            return;
        }
        PutLeftBackTo(into);
        return;
    }
    const std::size_t at = static_cast<std::size_t>(left_cursor - 1);
    if (!left_fits[at]) {
        Notice("That folder has its own code and files already", true);
        return;
    }
    PutLeftBackTo(left_folders[at]);
}

void App::DrawPickFolder(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 60, h = 560;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    Game head;
    head.title = "The game left in a title's place";
    DrawGameHead(c, x, y, w, head, "Which folder is it put back into?");
    std::vector<Row> rows;
    rows.push_back({"A new folder", "A: give its name", "A folder made in " + games_folder + " for it."});
    for (std::size_t k = 0; k < left_folders.size(); ++k) {
        const std::string& folder = left_folders[k];
        const std::size_t cut = folder.rfind('/');
        rows.push_back({cut == std::string::npos ? folder : folder.substr(cut + 1),
                        left_fits[k] ? "can take it" : "has its files (not for this)", folder});
    }
    DrawRows(c, x + 28, y + 96 + 12, w - 56, rows, left_cursor, 7);
    DrawHints(c, {{"A", left_cursor == 0 ? "Name it" : "Put it back here"}, {"B", "Back"}});
}

// ---------------------------------------------------------------------------------------------
// Duplicates: the files of games that are unpacked already

void App::OpenDups() {
    dup_list.clear();
    for (const Game& g : library) {
        for (const Game& d : g.dups) {
            dup_list.push_back({d, g.path, false});
        }
    }
    dup_cursor = 0;
    mode = Mode::Dups;
}

void App::UpdateDups(const Input& in) {
    const int n = static_cast<int>(dup_list.size());
    if (in.b) {
        mode = Mode::Settings;
        return;
    }
    if (in.up && dup_cursor > 0) {
        --dup_cursor;
    }
    if (in.down && dup_cursor < n - 1) {
        ++dup_cursor;
    }
    if (in.a && dup_cursor < n) {
        dup_list[dup_cursor].marked = !dup_list[dup_cursor].marked;
    }
    if (in.y && n) {
        const bool all = std::all_of(dup_list.begin(), dup_list.end(), [](const Dup& d) { return d.marked; });
        for (Dup& d : dup_list) {
            d.marked = !all;
        }
    }
    if (in.x) {
        std::size_t count = 0;
        std::uint64_t size = 0;
        for (const Dup& d : dup_list) {
            if (d.marked) {
                ++count;
                size += d.file.size;
            }
        }
        if (!count) {
            Notice("Nothing is marked: A marks a file, Y marks them all", true);
            return;
        }
        PutQuestion(Ask::DeleteMarked, "Delete " + Count(count, "file", "files") + "?",
                    "The " + Count(count, "marked file", "marked files") + " (" + HumanSize(size) +
                        ") are deleted from the card. Their games stay, unpacked for LayeredFS, with their saves and settings; without "
                        "the NUP file a game can't start with the game loader any more.",
                    "Delete them", "Back", true);
    }
}

void App::DeleteMarked() {
    int done = 0, failed = 0;
    for (const Dup& d : dup_list) {
        if (!d.marked) {
            continue;
        }
        bool ok = RemoveGame(d.file);
        if (!d.file.update.empty()) {
            ok = RemoveWithParts(d.file.update) && ok;
        }
        ok ? ++done : ++failed;
    }
    std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
    Rescan();
    OpenDups();
    Notice(failed ? Count(static_cast<std::size_t>(done), "file", "files") + " deleted; " + std::to_string(failed) + " couldn't be"
                  : Count(static_cast<std::size_t>(done), "file", "files") + " deleted",
           failed != 0);
}

void App::DrawDups(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 960, x = (W - w) / 2, y = 40, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 44, "Duplicates", 26, kColText);
    std::size_t marked = 0;
    std::uint64_t size = 0;
    for (const Dup& d : dup_list) {
        if (d.marked) {
            ++marked;
            size += d.file.size;
        }
    }
    const std::string said = dup_list.empty() ? "No file repeats a game that is unpacked already."
                                              : Count(dup_list.size(), "file", "files") + " of games unpacked already; " +
                                                    std::to_string(marked) + " marked (" + HumanSize(size) + ")";
    font.Draw(c, x + 28, y + 74, font.Truncate(said, 17, w - 56), 17, kColTextDim);
    std::vector<Row> rows;
    for (const Dup& d : dup_list) {
        Row row;
        row.label = d.file.title + "  -  " + d.file.file;
        row.value = HumanSize(d.file.size);
        row.check = d.marked;
        row.help = d.file.path + (d.file.update.empty() ? "" : " and " + d.file.update) + "   (unpacked in " + d.folder + "/)";
        rows.push_back(std::move(row));
    }
    if (!rows.empty()) {
        DrawRows(c, x + 28, y + 96, w - 56, rows, dup_cursor, 7);
        if (dup_cursor < static_cast<int>(rows.size())) {
            DrawHelp(c, x + 34, y + 96 + 7 * (kRowH + kRowGap) + 12, w - 68, rows[dup_cursor].help);
        }
        DrawHints(c, {{"A", "Mark"}, {"Y", "Mark all"}, {"X", "Delete marked"}, {"B", "Back"}});
    } else {
        DrawHints(c, {{"B", "Back"}});
    }
}

// ---------------------------------------------------------------------------------------------
// Extraction: the NUP, NSP and game card files on the card

namespace {

/// Where a cut or a join writes down what it is doing (Parts: finished by the next start when it was cut short).
const char* const kPartsJournal = "/nx2-flow/cache/parts-work.txt";

/// The rows of the extraction screen before its files: what is done with a file once it is unpacked, and romfs.bin in parts.
constexpr int kFilesTop = 2;

/// The kind of file a game is, in a word.
std::string FileKindName(const Game& g) {
    return g.form == Game::Form::Nup ? "NUP" : g.card_dump ? "XCI" : "NSP";
}

} // namespace

void App::OpenFiles() {
    if (mode != Mode::Files && mode != Mode::Cutting && mode != Mode::Unpack) {
        files_back = mode == Mode::Shelf ? Mode::Shelf : Mode::Settings;
    }
    files_list.clear();
    for (const Game& g : library) {
        if (g.form == Game::Form::Nup || g.form == Game::Form::Nsp) {
            files_list.push_back({g, {}});
        }
        // (a folder deleted since the games were read: its files are not unpacked any more)
        const bool folder_there = g.dups.empty() || Exists(g.path);
        for (const Game& d : g.dups) {
            files_list.push_back({d, folder_there ? g.path : std::string{}});
        }
    }
    std::stable_sort(files_list.begin(), files_list.end(), [](const FileRow& a, const FileRow& b) {
        return LowerCase(a.game.title) < LowerCase(b.game.title);
    });
    if (card_kind <= 0) {
        NoteCard(true);
    }
    files_cursor = std::clamp(files_cursor, 0, static_cast<int>(files_list.size()) + kFilesTop - 1);
    mode = Mode::Files;
}

void App::UpdateFiles(const Input& in) {
    const int n = static_cast<int>(files_list.size()) + kFilesTop;
    if (in.b) {
        mode = files_back;
        return;
    }
    if (in.up && files_cursor > 0) {
        --files_cursor;
    }
    if (in.down && files_cursor < n - 1) {
        ++files_cursor;
    }
    if (files_cursor < kFilesTop) {
        if (in.a || in.left || in.right) {
            if (files_cursor == 0) {
                unpack_keep = !unpack_keep;
            } else {
                romfs_parts = !romfs_parts;
                Extract::SetRomfsAlwaysInParts(romfs_parts);
            }
            // (written now: a menu closed with HOME never gets to Finish)
            SaveSettings();
        }
        return;
    }
    const FileRow& row = files_list[static_cast<std::size_t>(files_cursor - kFilesTop)];
    const Game& g = row.game;
    if (in.a) {
        if (!row.folder.empty()) {
            Notice("Unpacked already, in " + row.folder + "/");
        } else if (!g.error.empty()) {
            Notice("It can't be unpacked: " + g.error, true);
        } else {
            files_return = true;
            AskUnpack(g);
            if (ask == Ask::None && mode != Mode::PickGame) {
                files_return = false; // (it was told why not, at once)
            }
        }
        return;
    }
    if (in.x) {
        if (g.parts.size() > 1) {
            std::uint64_t largest = 0;
            for (std::size_t k = 1; k < g.parts.size(); ++k) {
                largest = std::max(largest, g.parts[k].size);
            }
            if (g.size >= (4ull << 30) && card_kind == 1) {
                Notice("The card is of the FAT32 kind: it takes no file of 4 GB or more, so this one stays in parts", true);
                return;
            }
            PutQuestion(Ask::Join, "Join its " + std::to_string(g.parts.size()) + " parts?",
                        "Its parts are added to the end of the first, one at a time, each deleted once it is there: the card needs room "
                        "for its largest part (" + HumanSize(largest) + ") besides them. " + HumanSize(g.size) +
                            " in all: some minutes. Don't turn the console off; if it is, the joining is finished the next time "
                            "nx2-flow opens.",
                        "Join them", "Back");
        } else if (g.size <= Parts::kPartSize) {
            Notice("It is under 4 GB: a card of any kind takes it whole");
        } else if (g.form == Game::Form::Folder) {
            Notice("A game folder isn't cut in parts", true);
        } else {
            const std::uint64_t count = (g.size + Parts::kPartSize - 1) / Parts::kPartSize;
            PutQuestion(Ask::Cut, "Cut it in " + std::to_string(count) + " parts?",
                        "For a card of the FAT32 kind, which takes no file of 4 GB or more: " + g.file + " becomes " + g.file +
                            ".001, .002... of 4 GB at most, which nx2-flow" + (g.form == Game::Form::Nup ? " and its game loader read" : " reads") +
                            " as the one file. The card needs room for one part (4 GB) besides it. Some minutes; don't turn the "
                            "console off (if it is, the cutting is finished the next time nx2-flow opens).",
                        "Cut it", "Back");
        }
        return;
    }
    if (in.y) {
        PutQuestion(Ask::DeleteFile, "Delete " + g.file + "?",
                    HumanSize(g.size) + (g.parts.size() > 1 ? " in " + std::to_string(g.parts.size()) + " parts" : std::string{}) +
                        (g.update.empty() ? std::string{} : ", and its update's file") + ". " +
                        (row.folder.empty() ? "It isn't unpacked: the game is gone from the card with it (its saves and settings stay)."
                                            : "Its game stays, unpacked in " + row.folder + "/."),
                    "Delete", "Back", true);
    }
}

void App::BeginCut(bool join) {
    if (files_cursor < kFilesTop || files_cursor >= kFilesTop + static_cast<int>(files_list.size())) {
        return;
    }
    cutting = files_list[static_cast<std::size_t>(files_cursor - kFilesTop)].game;
    MakeFolders(kCache);
    std::string error;
    bool ok;
    if (join) {
        std::vector<Nup::Part> parts;
        for (const Game::Part& p : cutting.parts) {
            parts.push_back({OnCard(p.path), p.size});
        }
        ok = Parts::StartJoin(parts, OnCard(kPartsJournal), error);
    } else {
        ok = Parts::StartSplit(OnCard(cutting.path), OnCard(kPartsJournal), error);
    }
    if (!ok) {
        PutQuestion(Ask::Told, join ? "The parts weren't joined" : "The file wasn't cut", "It can't be done: " + error + ".", "OK", "Back", true);
        return;
    }
    Platform::KeepAwake(true);
    cut_since = time;
    mode = Mode::Cutting;
}

void App::ResumeCut() {
    const std::string pending = Parts::Pending(OnCard(kPartsJournal));
    if (pending.empty()) {
        return;
    }
    std::string error;
    if (!Parts::Resume(OnCard(kPartsJournal), error)) {
        PutQuestion(Ask::Told, "A file was left half cut or joined", "It can't be finished: " + error + ". The file: " + pending, "OK", "Back", true);
        return;
    }
    cutting = Game{};
    cutting.title = "Finishing what was cut short";
    cutting.file = pending.substr(pending.rfind('/') + 1);
    cutting.path = pending;
    files_back = Mode::Shelf;
    Platform::KeepAwake(true);
    cut_since = time;
    mode = Mode::Cutting;
}

void App::UpdateCutting(const Input& in) {
    const Parts::Progress p = Parts::Look();
    if (p.finished) {
        FinishCutting(p);
        return;
    }
    if (in.b) {
        Notice("It can't be stopped half way: the file would be neither whole nor in parts");
    }
}

void App::FinishCutting(const Parts::Progress& p) {
    Platform::KeepAwake(false);
    Parts::Clear();
    std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
    Rescan();
    OpenFiles();
    if (!p.error.empty()) {
        PutQuestion(Ask::Told, p.joining ? "The parts weren't all joined" : "The file wasn't all cut",
                    "It " + p.error + ". Nothing of the game is lost: what is to be done is written down, and is finished the next "
                    "time nx2-flow opens.",
                    "OK", "Back", true);
        return;
    }
    Notice(p.joining ? "Joined into one file" : "Cut in parts: nx2-flow reads them as the one file");
}

void App::DrawFiles(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 1000, x = (W - w) / 2, y = 34, h = 616;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 44, "Extraction", 26, kColText);
    std::size_t unpacked = 0, in_parts = 0;
    for (const FileRow& r : files_list) {
        unpacked += r.folder.empty() ? 0 : 1;
        in_parts += r.game.parts.size() > 1 ? 1 : 0;
    }
    const std::uint64_t free = Extract::FreeSpace(OnCard("/"));
    const std::string card = std::string{"Card: "} + Parts::CardKindName(card_kind) + (free ? ", " + HumanSize(free) + " free" : std::string{});
    const int cw = font.Measure(card, 17);
    font.Draw(c, x + w - 28 - cw, y + 44, card, 17, card_kind == 1 ? kColWarnText : kColTextDim);
    const std::string said = files_list.empty() ? "No NUP, NSP or game card file is on the card."
                                                : Count(files_list.size(), "file", "files") + ": " + std::to_string(unpacked) +
                                                      " unpacked already, " + std::to_string(in_parts) + " in parts";
    font.Draw(c, x + 28, y + 74, font.Truncate(said, 17, w - 56), 17, kColTextDim);
    std::vector<Row> rows;
    rows.push_back({"Once a file is unpacked", unpack_keep ? "Keep the file" : "Delete the file",
                    "What is done with a NUP, NSP or game card file once its game is unpacked for LayeredFS. Deleted, it keeps room; "
                    "kept, a NUP can still start with the game loader. A game card's dump of several games is always kept.",
                    true});
    rows.push_back({"A game's files (romfs.bin)", romfs_parts ? "Always in parts" : "In parts when the card needs it",
                    "Unpacked, a game's files are one image, romfs.bin. On a card of the FAT32 kind, which takes no file of 4 GB or more, "
                    "a larger one is written as a folder of parts (romfs.bin/00, 01... of 4 GB), which kaiHEN 20261201 and later reads "
                    "as one. Always: in parts on any card. Not tried on a FAT32 card yet.",
                    true});
    for (const FileRow& r : files_list) {
        Row row;
        row.label = r.game.title + "  -  " + r.game.file;
        std::string value = FileKindName(r.game) + "  " + HumanSize(r.game.size);
        if (r.game.parts.size() > 1) {
            value += "  " + std::to_string(r.game.parts.size()) + " parts";
        }
        value += r.folder.empty() ? "  -  not unpacked" : "  -  unpacked";
        row.value = value;
        row.check = !r.folder.empty();
        std::string help = r.game.path;
        if (!r.game.update.empty()) {
            help += " and its update " + r.game.update;
        }
        if (!r.folder.empty()) {
            help += "   (unpacked in " + r.folder + "/)";
        }
        if (!r.game.error.empty()) {
            help += "   It can't be unpacked: " + r.game.error;
        } else if (r.game.size >= (4ull << 30) && r.game.parts.size() <= 1 && card_kind == 1) {
            help += "   Over 4 GB on a card of the FAT32 kind: X cuts it in parts.";
        }
        row.help = help;
        rows.push_back(std::move(row));
    }
    DrawRows(c, x + 28, y + 96, w - 56, rows, files_cursor, 7);
    if (files_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, y + 96 + 7 * (kRowH + kRowGap) + 12, w - 68, rows[files_cursor].help);
    }
    if (files_cursor < kFilesTop) {
        DrawHints(c, {{"A", "Change"}, {"B", "Back"}});
    } else {
        const Game& g = files_list[static_cast<std::size_t>(files_cursor - kFilesTop)].game;
        const bool unpacked_here = !files_list[static_cast<std::size_t>(files_cursor - kFilesTop)].folder.empty();
        std::vector<std::pair<const char*, const char*>> hints;
        if (!unpacked_here) {
            hints.push_back({"A", "Unpack"});
        }
        if (g.parts.size() > 1) {
            hints.push_back({"X", "Join parts"});
        } else if (g.size > Parts::kPartSize) {
            hints.push_back({"X", "Cut in parts"});
        }
        hints.push_back({"Y", "Delete"});
        hints.push_back({"B", "Back"});
        DrawHints(c, hints, unpacked_here ? -1 : 0);
    }
}

void App::DrawCutting(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 150, h = 330;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    const Parts::Progress p = Parts::Look();
    DrawGameHead(c, x, y, w, cutting, p.joining ? "Joining its parts" : "Cutting it in parts");
    const double part = p.total ? std::min(1.0, static_cast<double>(p.done) / static_cast<double>(p.total)) : 0.0;
    int ty = y + 96 + 46;
    font.Draw(c, x + 34, ty, font.Truncate(p.stage, 20, w - 68), 20, kColText);
    ty += 26;
    const int bx = x + 34, bw = w - 68;
    c.FillRoundRect(bx, ty, bw, 14, 7, kColRail);
    if (part > 0.0) {
        c.FillRoundRect(bx, ty, std::max(14, static_cast<int>(bw * part)), 14, 7, kColAccent);
    }
    ty += 44;
    const float seconds = time - cut_since;
    std::string said = HumanSize(p.done) + " of " + HumanSize(p.total);
    if (seconds > 2.0f && p.done) {
        said += "   " + Megabytes(static_cast<double>(p.done) / seconds) + "/s";
    }
    font.Draw(c, x + 34, ty, said, 17, kColTextDim);
    ty += 30;
    font.Draw(c, x + 34, ty, font.Truncate("Don't turn the console off. If it is, this is finished the next time nx2-flow opens.", 15, w - 68), 15,
              kColTextDim);
}

void App::LookAtDonors() {
    donors.clear();
    donors_asked = true;
    const Game* game = Selected();
    if (game && lfs.usable) {
        donors = Platform::DonorTitles(game->kind ? game->kind : 1, game->aspace, game->title_id, Value(game_cfg, "self") != "off");
    }
}

void App::PutQuestion(Ask what, std::string title, std::string text, std::string yes, std::string no, bool warning) {
    ask = what;
    ask_title = std::move(title);
    ask_text = std::move(text);
    ask_yes = std::move(yes);
    ask_no = std::move(no);
    ask_warning = warning;
    ask_x.clear();
}

Request App::UpdateAsk(const Input& in) {
    if (in.b) {
        if (ask == Ask::Dump) {
            Extract::CardDone();
        }
        ask = Ask::None;
        pending_launch = {};
        return {};
    }
    if (in.x && !ask_x.empty()) {
        const Ask what = ask;
        ask = Ask::None;
        if (what == Ask::Dump) {
            BeginDump(true);
            return {};
        }
        if (what == Ask::LeftGame) {
            OpenPickFolder();
            return {};
        }
        if (what == Ask::BitsSure) {
            layered_start.bits_ok = true;
            layered_pending = true;
            busy = "Putting the game in place...";
            return {};
        }
        if (what == Ask::UsbSpeed) {
            UsbSpeedAccepted();
            return {};
        }
        if (what == Ask::CardOut || what == Ask::Bits || what == Ask::Services) {
            // the screen before its start through LayeredFS: another title chosen there, and Start
            OpenPrestart();
        } else if (what == Ask::SmallSave) {
            PutQuestion(Ask::Enlarge, "Enlarge the title's save?", kEnlargeText, "", "No", true);
            ask_x = "Yes, enlarge it";
        } else if (what == Ask::DeleteDups) {
            if (Game* game = Selected()) {
                Settings cfg = ReadSettings(game->Folder() + "/game.cfg");
                cfg["keep_file"] = "on";
                MakeFolders(game->Folder());
                WriteSettings(game->Folder() + "/game.cfg", cfg);
                Launch(*game);
            }
        } else if (what == Ask::DeleteMarkedSure) {
            DeleteMarked();
        } else if (what == Ask::DeleteFileSure && files_cursor >= kFilesTop && files_cursor < kFilesTop + static_cast<int>(files_list.size())) {
            const Game& g = files_list[static_cast<std::size_t>(files_cursor - kFilesTop)].game;
            bool ok = RemoveGame(g);
            if (!g.update.empty()) {
                ok = RemoveWithParts(g.update) && ok;
            }
            std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
            Rescan();
            OpenFiles();
            Notice(ok ? "Deleted" : "Not all of it could be deleted", !ok);
        } else if (what == Ask::Enlarge) {
            busy = "Copying each save, then enlarging it. Don't turn the console off...";
            layered_pending = true;
            layered_start.warned = false;
            enlarge_pending = true;
        }
        return {};
    }
    if (!in.a || ask_yes.empty()) {
        return {}; // (a question whose yes is X alone: A says nothing)
    }
    const Ask what = ask;
    ask = Ask::None;
    Game* game = Selected();
    switch (what) {
    case Ask::OpenAdvanced:
        advanced_cursor = 0;
        mode = Mode::Advanced;
        break;
    case Ask::DeleteSlot:
        if (game) {
            const bool in_use = SlotInUse() == ask_name;
            if (!RemoveFolder(SlotDir(*game, ask_name))) {
                Notice("Not all of \"" + ask_name + "\" could be deleted", true);
            } else if (in_use) {
                Notice("\"" + ask_name + "\" deleted. The game uses the default slot again.");
            } else {
                Notice("\"" + ask_name + "\" deleted");
            }
            if (in_use) {
                game_cfg["save"].clear();
                game->slot.clear();
                WriteGameCfg();
            }
            LookAtSlots();
            saves_cursor = std::min(saves_cursor, static_cast<int>(save_slots.size()) - 1);
        }
        break;
    case Ask::MakeSlot:
        MakeSlot(ask_name, ask_copy);
        break;
    case Ask::LeaveTransfer:
        LeaveTransfer();
        break;
    case Ask::LaunchWarning: {
        Request req = std::move(pending_launch);
        pending_launch = {};
        if (req.kind == Request::Kind::Launch) {
            Finish();
            return req;
        }
        break;
    }
    case Ask::Unpack:
        BeginUnpack();
        break;
    case Ask::Dump:
        BeginDump(false);
        break;
    case Ask::DeleteFile:
        PutQuestion(Ask::DeleteFileSure, "Sure? This can't be undone",
                    "The file is deleted for good: there is no bin to take it back from. Its saves and settings stay.", "", "No, keep it", true);
        ask_x = "Yes, delete it";
        break;
    case Ask::Cut:
        BeginCut(false);
        break;
    case Ask::Join:
        BeginCut(true);
        break;
    case Ask::Exit:
        Finish();
        return {Request::Kind::Exit, {}, {}};
    case Ask::ProgressOff:
        progress_screens = false;
        settings_changed = true;
        break;
    case Ask::SmallSave:
        layered_start.warned = true;
        layered_pending = true;
        busy = "Putting the game in place...";
        break;
    case Ask::LeftGame:
        if (!left_home.empty()) {
            PutLeftBackTo(left_home);
        } else {
            OpenPickFolder();
        }
        break;
    case Ask::Services:
        layered_start.svc_ok = true;
        layered_pending = true;
        busy = "Putting the game in place...";
        break;
    case Ask::StopUnpack:
        Extract::Cancel();
        break;
    case Ask::UseLoaderSaves:
        UseLoaderSaves();
        break;
    case Ask::Bits:
        PutQuestion(Ask::BitsSure, "Start it anyway? It will most likely fail", kBitsSure, "", "No, choose another title", true);
        ask_x = "Yes, start it all the same";
        break;
    case Ask::DeleteMarked:
        // (the second question: yes is X alone, so that two presses of A don't delete)
        PutQuestion(Ask::DeleteMarkedSure, "Sure? This can't be undone",
                    "The marked files are deleted for good: there is no bin to take them back from.", "", "No, keep them", true);
        ask_x = "Yes, delete them";
        break;
    case Ask::DeleteDups:
        if (game) {
            bool removed = true;
            for (const Game& d : game->dups) {
                removed = RemoveGame(d) && removed;
                if (!d.update.empty()) {
                    removed = RemoveWithParts(d.update) && removed;
                }
            }
            game->dups.clear();
            for (Game& in_library : library) {
                if (in_library.path == game->path) {
                    in_library.dups.clear();
                }
            }
            std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
            if (!removed) {
                Notice("Not all of the file could be deleted: delete it by hand", true);
            }
            Launch(*game);
        }
        break;
    case Ask::UsbSpeed:
        UsbSpeedAccepted();
        break;
    case Ask::Told:
    case Ask::BitsSure:
    case Ask::DeleteFileSure:
    case Ask::DeleteMarkedSure:
    case Ask::CardOut:
    case Ask::Enlarge:
    case Ask::None:
        break;
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// A game's options

void App::OpenSheet() {
    Game* game = Selected();
    if (!game || game->id.empty()) {
        Notice("This file has no game this can read", true);
        return;
    }
    game_cfg = ReadSettings(game->Folder() + "/game.cfg");
    mod_sets = ModSets(*game);
    sheet_cursor = 0;
    donors.clear();
    donors_asked = false; // (asked when the row is first changed: reading every title's name takes a moment)
    mode = Mode::Sheet;
    // (the focus on the row that was the first before the stand-in's two were put over it: an A pressed too soon must not turn
    // the stand-in off)
    const std::vector<Row> rows = SheetRows();
    for (std::size_t k = 0; k < rows.size(); ++k) {
        if (rows[k].id == 0) {
            sheet_cursor = static_cast<int>(k);
        }
    }
}

bool App::WriteGameCfg() {
    const Game* game = Selected();
    if (!game) {
        return false;
    }
    MakeFolders(game->Folder());
    if (!WriteSettings(game->Folder() + "/game.cfg", game_cfg)) {
        Notice("The card couldn't be written to", true);
        return false;
    }
    return true;
}

std::vector<App::Row> App::SheetRows() {
    std::vector<Row> rows;
    const Game* game = Selected();
    if (!game) {
        return rows;
    }
    rows.push_back({"Detailed log", Exists(game->Folder() + "/debug") ? "On" : "Off",
                    "Every call the game makes is written to its log. Slower: for a report of a game that doesn't run.", true});
    const bool mods_on = Value(game_cfg, "mods") != "off";
    rows.push_back({"Mods", mods_on ? "On" : "Off",
                    "Off: the game starts with its own files alone, and no code of a mod is loaded. The mod set is kept for later.", true});
    const std::string set = Value(game_cfg, "modset");
    const bool there = set.empty() || std::find(mod_sets.begin(), mod_sets.end(), set) != mod_sets.end();
    rows.push_back({"Mod set", set.empty() ? "mods (default)" : there ? set : set + " (not there)",
                    "The folder of files laid over the game's own: mods/, or one of the folders of modsets/ in the game's folder.", true});
    // (the set's Code/ folder: hook files, .nxh, code made for one game and one version of it that the loader maps as the game starts)
    std::vector<std::string> code_files;
    ListFolders(folder_of_set(*game, set) + "/Code", &code_files);
    const auto hook_files = std::count_if(code_files.begin(), code_files.end(), [](const std::string& name) {
        return name.size() > 4 && name.compare(name.size() - 4, 4, ".nxh") == 0;
    });
    const bool hooks_on = Value(game_cfg, "hooks") != "off";
    const std::string files_said = hook_files == 0 ? "none in this set" : std::to_string(hook_files) + (hook_files == 1 ? " file" : " files");
    rows.push_back({"Code mods", !mods_on ? "Off (mods are off)" : (hooks_on ? "On, " : "Off, ") + files_said,
                    "Files .nxh in the mod set's Code/ folder: code made for this game and this version of it, run as the game "
                    "starts. Each is checked first and the log says what was used. Off: none of them is loaded.", true});
    rows.push_back({"Saved data", SlotInUse(),
                    "The slot of saved data the game uses. A opens the slots: pick another, make an empty one, copy this one. "
                    "Started through LayeredFS, a slot's saves are apart from the game loader's: one for each user."});
    // How it starts: through kaiHEN's LayeredFS (in place of a title installed on the console), or with the game loader
    const bool only_layered = game->form != Game::Form::Nup && !NupDup(*game);
    const std::string said = Value(game_cfg, "start");
    std::string start = only_layered    ? "Through LayeredFS (the only way for it)"
                        : said.empty()  ? std::string{"As the menu says ("} + (start_layered ? "through LayeredFS)" : "the game loader)")
                        : said == "layered" ? "Through LayeredFS"
                                            : "With the game loader";
    std::string start_help = only_layered
                                 ? "This game is a folder unpacked for LayeredFS (or an NSP file to be): it runs in place of a title "
                                   "installed on the console, with its own code and graphics, as on its own console."
                                 : "Through LayeredFS it runs in place of a title installed on the console, as on its own console: the NUP "
                                   "file is unpacked once for it (and deleted). The game loader runs it from the NUP file, as before.";
    if (!lfs.usable) {
        start_help += " Now: " + lfs.why;
    }
    rows.push_back({"Start", start, start_help, !only_layered});
    const bool layered = StartsLayered(*game);
    std::string donor = Value(game_cfg, "donor"), donor_said = "Automatic";
    if (donor == "current") {
        donor_said = "The title the menu is opened over";
    } else if (donor == "random") {
        donor_said = "At random";
    } else if (donor.size() == 16) {
        donor_said = "The title " + donor;
        for (const auto& [id, name] : donors) {
            if (id == std::strtoull(donor.c_str(), nullptr, 16)) {
                donor_said = name;
            }
        }
    }
    const char* kind_rule = game->kind == 2   ? "A native game runs in place of a native title."
                            : game->kind == 3 ? "An enhanced edition (or a game for the earlier console with improvements for this one) runs in place of an enhanced edition, or of any 64-bit title of the earlier console."
                            : game->kind == 4 ? "A 32-bit game runs in place of a title of the earlier console: a 32-bit one with the same address space first, else a 64-bit one whose main.npdm has been read (with kaiHEN 20261201 or later, made 32-bit). Never in place of a native title or an enhanced edition."
                                              : "A game run in the compatibility mode runs in place of another such title.";
    rows.push_back({"In place of", layered ? donor_said : "(through LayeredFS only)",
                    std::string{"The installed title the game runs in place of: its saves are swapped with the game's while it runs, and put "
                                "back when nx2-flow is opened again. Automatic: the title the menu is opened over when it fits, else another. "} +
                        kind_rule,
                    layered});
    rows.push_back({"May replace its own copy", Value(game_cfg, "self") == "off" ? "No" : "Yes",
                    "Whether the game may run in place of its own installed copy, which then gives it its installed update, added content "
                    "and saves (they may not match the version unpacked here).",
                    layered});
    const std::string whole = Value(game_cfg, "whole");
    rows.push_back({"Whole RomFS",
                    !layered        ? "(through LayeredFS only)"
                    : whole.empty() ? std::string{"As the menu says ("} + (whole_romfs ? "on)" : "off)")
                    : whole == "on" ? "On"
                                    : "Off",
                    kWholeHelp, layered});
    std::string advanced;
    if (const std::string memory = Value(game_cfg, "memory"); !memory.empty()) {
        advanced = "memory " + memory + " MB";
    }
    if (const std::string room = Value(game_cfg, "room"); !room.empty()) {
        advanced += (advanced.empty() ? "" : ", ") + std::string{"room "} + room + " MB";
    }
    rows.push_back({"Advanced", advanced.empty() ? "Automatic" : advanced,
                    "The memory the game is told of and the room the loader keeps. They can keep a game from starting."});
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const bool has_log = Exists(folder + "/log.txt");
    if (has_crash || has_log) {
        const std::string help = has_crash && has_log
                                     ? "Shows the header and last lines of crash.txt right here, without pulling the card. X switches to log.txt inside."
                                     : has_crash ? "Shows the header and last lines of crash.txt right here, without pulling the card."
                                                 : "Shows the header and last lines of log.txt right here, without pulling the card.";
        rows.push_back({has_crash ? "View crash log" : "View last log", has_crash ? "crash.txt" : "log.txt", help});
    }
    for (std::size_t k = 0; k < rows.size(); ++k) {
        rows[k].id = static_cast<int>(k); // (pushed in SheetRow's order)
    }
    // (through LayeredFS: the game's saves read and written straight in its slot on the card, or swapped with the title's)
    const int game_kind = game->kind ? game->kind : 1;
    const bool standin_now = standin_on(Value(game_cfg, "standin"), game_kind);
    Row standin_row{"Service stand-in",
                    game_kind == 4 ? "Off (not for a 32-bit game)" : standin_now ? "On" : "Off",
                    "IF THE GAME CLOSES WITH AN ERROR AS IT STARTS, SET THIS TO OFF. On (the default): helps many games start and "
                    "run in place of another title, and is what keeps their saves on the card. Off also turns Saves on the card "
                    "off: the saves are then swapped with the title's.",
                    game_kind != 4};
    standin_row.id = kSheetStandin;
    Row sd_saves{"Saves on the card",
                 !standin_now ? "Off (needs the service stand-in)" : Value(game_cfg, "sdsaves") == "off" ? "Off" : "On",
                 "On (the default): started through LayeredFS, the game reads and writes its saves straight in its slot on the card, and "
                 "the saves of the title it runs in place of are never touched. It takes kaiHEN 20261201 or later and the service "
                 "stand-in (/nx2-flow/standin.nso); not for a 32-bit game. Off: the slot's saves are swapped with the title's while the "
                 "game runs, as before. The saves are the same either way: switch whenever a game has trouble saving.",
                 standin_now};
    sd_saves.id = kSheetSdSaves;
    // (a row for each mod set, to check several at once for a start through LayeredFS)
    std::vector<Row> mod_rows;
    {
        const std::vector<std::string> checked = mods_checked(Value(game_cfg, "modson"));
        const bool mods_are_on = Value(game_cfg, "mods") != "off";
        for (std::size_t k = 0; k < mod_sets.size(); ++k) {
            const bool on = std::find(checked.begin(), checked.end(), mod_sets[k]) != checked.end();
            Row mod{"Mod: " + mod_sets[k], !mods_are_on ? "Off (mods are off)" : on ? "On" : "Off",
                    "Checked (A, or Left/Right): this mod is laid over the game's files when it starts through LayeredFS, together with "
                    "the others checked, in this order: a file two of them have is taken from the lower one. With none checked, the "
                    "one mod set chosen above is used. The game loader uses the mod set above alone.",
                    true};
            mod.check = on && mods_are_on;
            mod.id = kSheetModItem + static_cast<int>(k);
            mod_rows.push_back(std::move(mod));
        }
    }
    if (!sheet_layered) {
        // (first of all: they decide how the game starts through LayeredFS)
        rows.insert(rows.begin(), {standin_row, sd_saves});
        // (advanced, LayeredFS: graphics memory, after Whole RomFS. Not on the screen before a start)
        const int gpu = GpuForced(Value(game_cfg, "gpu"));
        Row gpu_row{"Graphics memory (LayeredFS, advanced)",
                    !layered ? "(through LayeredFS only)" : gpu ? "Forced: " + std::to_string(gpu) + " MB" : std::string{"The game's own"},
                    "Through LayeredFS, the title's main.npdm gets the game's graphics memory (its word 0x10) where the game's is "
                    "larger: the game's own, the default. Forced: exactly that many MB, larger or smaller, in any title's place "
                    "(kaiHEN 20261201 or later). Too little closes the game as it starts (at 1 MB a game did); nothing else is harmed.",
                    layered};
        gpu_row.id = kSheetGpu;
        auto at_whole = std::find_if(rows.begin(), rows.end(), [](const Row& r) { return r.id == kSheetWhole; });
        rows.insert(at_whole == rows.end() ? rows.end() : at_whole + 1, gpu_row);
        for (const Row& mod : mod_rows) {
            rows.push_back(mod);
        }
    }
    if (!sheet_layered) {
        Row place{"Views and folders", "A", "The views of your own and the folders this game is in: A to choose them."};
        place.id = kSheetPlace;
        rows.push_back(std::move(place));
    }
    if (sheet_layered) {
        // The screen before its start through LayeredFS (nx2-layered's): the title it runs in place of, its saves, whole RomFS,
        // whether to show this again, and Start. Whether it may replace its own copy stays in the full options (Y).
        std::vector<Row> only;
        // (Whole RomFS stays in the game's options: Y on the shelf)
        for (const int id : {kSheetDonor, kSheetSaves}) {
            for (Row& row : rows) {
                if (row.id == id) {
                    only.push_back(std::move(row));
                }
            }
        }
        for (Row& row : only) {
            if (row.id != kSheetSaves) {
                continue;
            }
            row.arrows = true;
            if (preview.ok && preview.self) {
                // (in place of itself: its saves on the console are its own; a slot of the card only if chosen for that)
                const std::string self_save = Value(game_cfg, "selfsave");
                row.label = "Saves (in place of itself)";
                row.value = self_save.empty() ? "The console's saves (recommended)" : "Slot " + self_save;
                row.help = "The game runs in place of its own installed copy, so its saves on the console are its own: recommended, as a "
                           "plain start of it uses them. Left/Right: one of the card's slots instead; the console's own saves are copied "
                           "aside and put back the next time nx2-flow opens.";
            } else {
                row.help = "Which slot of saves on the card the game plays with, one save for each user (" + SlotDir(*game, SlotInUse()) +
                           "/). Left/Right: another slot; A opens the slots, to make or copy one. An empty slot starts the game anew.";
            }
        }
        if (preview.ok && preview.self) {
            // (in place of itself neither is put in: lfs_run.c's move_in skips the stand-in for the game's own title)
            standin_row.value = "Not used (in place of itself)";
            sd_saves.value = "Not used (in place of itself)";
        }
        only.insert(only.begin(), {standin_row, sd_saves});  // (first of all, as in the game's options)
        for (const Row& mod : mod_rows) {
            only.push_back(mod);
        }
        const bool shown = Value(game_cfg, "prestart") != "off";
        Row ask_row{"Don't show this again", shown ? "No" : "Yes",
                    "Yes: A on this game starts it at once with these settings. The Start settings button on the shelf opens this screen "
                    "again, where this can be set back.",
                    true};
        ask_row.id = kSheetAsk;
        only.push_back(std::move(ask_row));
        // (the button of this screen, last and with the focus: A on it, or + anywhere, starts the game)
        Row go{"START GAME", "", "", false};
        go.id = kSheetGo;
        go.primary = true;
        if (!preview.ok) {
            go.help = "Can't start now: " + preview.why;
        } else if (preview.self) {
            go.help = Value(game_cfg, "selfsave").empty()
                          ? "Starts the game in place of itself (its installed copy), with the console's saves: its code and files are put "
                            "in place of the installed ones, its saves aren't touched, and it is started."
                          : "Starts the game in place of itself (its installed copy) with the slot above: the console's saves are copied "
                            "aside, the slot's put in their place, and it is started.";
        } else {
            // (Saves on the card: the slot is read in place, the title's own saves stay; else they are swapped while it runs)
            const bool saves_on_card = game_kind != 4 && standin_now && Value(game_cfg, "sdsaves") != "off";
            go.help = "Starts the game with these settings: its code and files are put in place of " + preview.name +
                      (preview.random ? " (or another taken at random)" : "") +
                      (saves_on_card ? ", its saves read and written in the slot above on the card (the title's own aren't touched), "
                                       "and the title is started."
                                     : ", its saves (the slot above) in that title's, and the title is started.");
        }
        only.push_back(std::move(go));
        return only;
    }
    return rows;
}

void App::ChangeSheet(int row, int dir, bool press) {
    Game* game = Selected();
    if (!game) {
        return;
    }
    if (row == kSheetGpu) {
        constexpr int n = static_cast<int>(sizeof kGpuChoices / sizeof *kGpuChoices);
        const int now = GpuForced(Value(game_cfg, "gpu"));
        int k = 0;
        while (k < n && kGpuChoices[k] != now) {
            ++k;
        }
        const int to = kGpuChoices[((k == n ? 0 : k) + (dir < 0 ? n - 1 : 1)) % n];
        if (to) {
            game_cfg["gpu"] = std::to_string(to);
        } else {
            game_cfg.erase("gpu");
        }
        WriteGameCfg();
        return;
    }
    if (row == kSheetStandin) {
        const int kind = game->kind ? game->kind : 1;
        if (kind == 4) {
            return;
        }
        // (the other of what it is now; said in game.cfg only when it isn't the default for the game's kind)
        const bool to = !standin_on(Value(game_cfg, "standin"), kind);
        if (to == standin_default(kind)) {
            game_cfg.erase("standin");
        } else {
            game_cfg["standin"] = to ? "on" : "off";
        }
        WriteGameCfg();
        return;
    }
    if (row == kSheetSdSaves) {
        if (!standin_on(Value(game_cfg, "standin"), game->kind ? game->kind : 1)) {
            return;  // (locked while the stand-in is off)
        }
        if (Value(game_cfg, "sdsaves") == "off") {
            game_cfg.erase("sdsaves");
        } else {
            game_cfg["sdsaves"] = "off";
        }
        WriteGameCfg();
        return;
    }
    if (row >= kSheetModItem && row < kSheetModItem + static_cast<int>(mod_sets.size())) {
        // a mod checked or not: the names kept in the folder's order
        const std::string& name = mod_sets[static_cast<std::size_t>(row - kSheetModItem)];
        std::vector<std::string> checked = mods_checked(Value(game_cfg, "modson"));
        const auto found = std::find(checked.begin(), checked.end(), name);
        if (found != checked.end()) {
            checked.erase(found);
        } else {
            checked.push_back(name);
        }
        std::string said;
        for (const std::string& set : mod_sets) {
            if (std::find(checked.begin(), checked.end(), set) != checked.end()) {
                said += (said.empty() ? "" : "|") + set;
            }
        }
        if (said.empty()) {
            game_cfg.erase("modson");
        } else {
            game_cfg["modson"] = said;
            game_cfg.erase("mods");  // (checking one turns the mods on)
        }
        WriteGameCfg();
        return;
    }
    const std::string folder = game->Folder();
    switch (row) {
    case kSheetLog: {
        const std::string file = folder + "/debug";
        if (Exists(file)) {
            std::remove(OnCard(file).c_str());
        } else {
            MakeFolders(folder);
            if (std::FILE* f = std::fopen(OnCard(file).c_str(), "wb")) {
                std::fclose(f);
            } else {
                Notice("The card couldn't be written to", true);
            }
        }
        break;
    }
    case kSheetModsOn:
    case kSheetHooks: {
        const char* key = row == kSheetModsOn ? "mods" : "hooks";
        if (Value(game_cfg, key) == "off") {
            game_cfg.erase(key);
        } else {
            game_cfg[key] = "off";
        }
        WriteGameCfg();
        break;
    }
    case kSheetMods: {
        std::vector<std::string> choices{""};
        choices.insert(choices.end(), mod_sets.begin(), mod_sets.end());
        const std::string now = Value(game_cfg, "modset");
        int at = 0;
        for (std::size_t k = 0; k < choices.size(); ++k) {
            if (choices[k] == now) {
                at = static_cast<int>(k);
            }
        }
        const int n = static_cast<int>(choices.size());
        game_cfg["modset"] = choices[(at + dir + n) % n];
        WriteGameCfg();
        break;
    }
    case kSheetAsk:
        game_cfg["prestart"] = Value(game_cfg, "prestart") == "off" ? "" : "off";
        WriteGameCfg();
        break;
    case kSheetGo:
        if (press) {
            PrestartStart();
        }
        break;
    case kSheetSaves:
        if (sheet_layered && !press) {
            // (the screen before the start: Left/Right go through the slots; in place of itself, the console's saves first)
            LookAtSlots();
            const bool self = preview.ok && preview.self;
            std::vector<std::string> choices;
            if (self) {
                choices.push_back("");
            }
            choices.insert(choices.end(), save_slots.begin(), save_slots.end());
            const char* key = self ? "selfsave" : "save";
            std::string now = Value(game_cfg, key);
            if (!self && now.empty()) {
                now = "default";
            }
            int at = 0;
            for (std::size_t k = 0; k < choices.size(); ++k) {
                if (choices[k] == now) {
                    at = static_cast<int>(k);
                }
            }
            const int n = static_cast<int>(choices.size());
            const std::string next = choices[(at + (dir < 0 ? -1 : 1) + n) % n];
            game_cfg[key] = !self && next == "default" ? "" : next;
            WriteGameCfg();
            break;
        }
        if (press) {
            LookAtSlots();
            saves_cursor = 0;
            for (std::size_t k = 0; k < save_slots.size(); ++k) {
                if (save_slots[k] == SlotInUse()) {
                    saves_cursor = static_cast<int>(k);
                }
            }
            mode = Mode::Saves;
        }
        break;
    case kSheetStart: {
        if (game->form != Game::Form::Nup && !NupDup(*game)) {
            break;
        }
        static const char* const choices[] = {"", "layered", "loader"};
        const std::string now = Value(game_cfg, "start");
        int at = now == "layered" ? 1 : now == "loader" ? 2 : 0;
        at = (at + (dir < 0 ? 2 : 1)) % 3;
        game_cfg["start"] = choices[at];
        WriteGameCfg();
        break;
    }
    case kSheetDonor: {
        if (!StartsLayered(*game)) {
            break;
        }
        if (!donors_asked) {
            LookAtDonors();
        }
        // Automatic, the title the menu is opened over, at random, then each title that fits
        std::vector<std::string> choices{"", "current", "random"};
        for (const auto& [id, name] : donors) {
            char hex[20];
            std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(id));
            choices.push_back(hex);
        }
        const std::string now = Value(game_cfg, "donor");
        int at = 0;
        for (std::size_t k = 0; k < choices.size(); ++k) {
            if (choices[k] == now) {
                at = static_cast<int>(k);
            }
        }
        const int n = static_cast<int>(choices.size());
        game_cfg["donor"] = choices[(at + (dir < 0 ? -1 : 1) + n) % n];
        WriteGameCfg();
        if (donors.empty() && lfs.usable) {
            Notice("No title on this console fits this game: insert or install one of its kind", true);
        }
        break;
    }
    case kSheetSelf:
        if (!StartsLayered(*game)) {
            break;
        }
        game_cfg["self"] = Value(game_cfg, "self") == "off" ? "" : "off";
        WriteGameCfg();
        donors_asked = false;
        break;
    case kSheetWhole: {
        if (!StartsLayered(*game)) {
            break;
        }
        static const char* const choices[] = {"", "on", "off"};
        const std::string now = Value(game_cfg, "whole");
        int at = now == "on" ? 1 : now == "off" ? 2 : 0;
        at = (at + (dir < 0 ? 2 : 1)) % 3;
        game_cfg["whole"] = choices[at];
        WriteGameCfg();
        break;
    }
    case kSheetAdvanced:
        if (press) {
            PutQuestion(Ask::OpenAdvanced, "Advanced options",
                        "These can keep a game from starting; change them only if you know what they do. Each can be put back to "
                        "automatic, which is right for nearly every game.",
                        "I understand", "Back", true);
        }
        break;
    case kSheetViewLog:
        if (press) {
            OpenLogViewer(Exists(folder + "/crash.txt"));
        }
        break;
    case kSheetPlace:
        if (press) {
            OpenPlace();
        }
        break;
    default:
        break;
    }
}

void App::UpdateSheet(const Input& in) {
    const std::vector<Row> rows = SheetRows();
    const int count = static_cast<int>(rows.size());
    if (count > 0 && sheet_cursor >= count) {
        sheet_cursor = count - 1;
    }
    if (in.b || (in.y && !sheet_layered)) {
        mode = Mode::Shelf; // (the screen before a start, too: back to the shelf, nothing started)
        sheet_layered = false;
        return;
    }
    if (sheet_layered && in.y && preview.ok && preview.small) {
        PutQuestion(Ask::Enlarge, "Enlarge the title's save?", kEnlargeText, "", "No", true);
        ask_x = "Yes, enlarge it";
        return;
    }
    if (in.up && sheet_cursor > 0) {
        --sheet_cursor;
    }
    if (in.down && sheet_cursor < count - 1) {
        ++sheet_cursor;
    }
    const int id = sheet_cursor < count ? rows[sheet_cursor].id : -1;
    const Settings before = game_cfg;
    if (in.left) {
        ChangeSheet(id, -1, false);
    }
    if (in.right) {
        ChangeSheet(id, 1, false);
    }
    if (in.a) {
        ChangeSheet(id, 1, true);
    }
    if (in.x && !sheet_layered) {
        BeginHealthCheck();
    }
    if (!sheet_layered || mode != Mode::Sheet) {
        return;
    }
    if (in.plus) {
        PrestartStart();
        return;
    }
    // (what the start would do, asked again when the title, the saves or the stand-in changed)
    if (Value(before, "donor") != Value(game_cfg, "donor") || Value(before, "save") != Value(game_cfg, "save") ||
        Value(before, "selfsave") != Value(game_cfg, "selfsave") || Value(before, "standin") != Value(game_cfg, "standin") ||
        Value(before, "sdsaves") != Value(game_cfg, "sdsaves")) {
        RefreshPreview();
    }
}

void App::BeginHealthCheck() {
    if (!Selected()) {
        return;
    }
    health_pending = true;
    busy = "Checking the NUP file...";
}

void App::FinishHealthCheck() {
    health_pending = false;
    busy.clear();
    const Game* game = Selected();
    if (!game) {
        return;
    }
    health_report = Nup::CheckHealth(NupPartsOf(*game));
    mode = Mode::Health;
}

void App::UpdateHealth(const Input& in) {
    if (in.b || in.y) {
        mode = Mode::Sheet;
    }
}

void App::OpenLogViewer(bool crash) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const bool has_log = Exists(folder + "/log.txt");
    log_is_crash = crash && has_crash;
    log_can_switch = has_crash && has_log;
    log_card_path = folder + (log_is_crash ? "/crash.txt" : "/log.txt");
    log_preview = ReadLogPreview(OnCard(log_card_path));
    log_wrapped = WrapLogLines(font, log_preview.lines, 15, 1140 - 96);
    const int max_scroll = std::max(0, static_cast<int>(log_wrapped.size()) - kLogVisible);
    // Start at the top for crash.txt (summary header first) and at the tail for log.txt.
    log_scroll = log_is_crash ? 0 : max_scroll;
    mode = Mode::LogViewer;
}

void App::UpdateLogViewer(const Input& in) {
    if (in.b) {
        mode = Mode::Sheet;
        return;
    }
    if (in.x && log_can_switch) {
        OpenLogViewer(!log_is_crash);
        return;
    }
    const int max_scroll = std::max(0, static_cast<int>(log_wrapped.size()) - kLogVisible);
    if (in.up && log_scroll > 0) {
        --log_scroll;
    }
    if (in.down && log_scroll < max_scroll) {
        ++log_scroll;
    }
    constexpr int page = kLogVisible - 2;
    if (in.l || in.zl || in.left) {
        log_scroll = std::max(0, log_scroll - page);
    }
    if (in.r || in.zr || in.right) {
        log_scroll = std::min(max_scroll, log_scroll + page);
    }
}

std::vector<App::Row> App::AdvancedRows() {
    std::vector<Row> rows;
    const std::string memory = Value(game_cfg, "memory");
    // (what the game loader told the game at its last start, and what it learned: told-last and told-learned, the loader's)
    std::string last, learned;
    bool short_of = false;
    if (const Game* game = Selected()) {
        const Settings told = ReadSettings(game->Folder() + "/told-last");
        last = Value(told, "mb");
        short_of = Value(told, "short") == "1";
        learned = Value(ReadSettings(game->Folder() + "/told-learned"), "mb");
    }
    std::string shown;
    if (!memory.empty()) {
        shown = memory + " MB" + (!last.empty() && last != memory ? " (last start: " + last + " MB)" : "");
    } else if (!learned.empty()) {
        shown = "Automatic: " + learned + " MB, learned";
    } else {
        shown = last.empty() ? "Automatic" : "Automatic (last start: " + last + " MB)";
    }
    if (short_of) {
        shown += ", ran short";  // (the last start had a mapping refused for lack of memory: told of more than there was)
    }
    rows.push_back({"Memory the game is told of", shown,
                    "How much memory the game believes the console has, from " + std::to_string(kMemoryLow) + " to " +
                        std::to_string(kMemoryHigh) + " MB, told as set even past what the console has (some games only check it at their start). "
                        "Automatic: the loader decides (and, with Learn the memory on, a game that stands still at its start with less is told "
                        "of 8992 MB the next time: \"learned\"). \"Ran short\": the last start ran out of the memory there really is; a lower figure may help. "
                        "X puts it back to automatic and forgets what was learned.",
                    true});
    const std::string room = Value(game_cfg, "room");
    rows.push_back({"Room the loader keeps for itself", room.empty() ? "Automatic (" + std::to_string(kRoomDefault) + " MB)" : room + " MB",
                    "Memory kept out of the game's reach for the loader's own work, from " + std::to_string(kRoomLow) + " to " +
                        std::to_string(kRoomHigh) + " MB. X puts it back to automatic.",
                    true});
    rows.push_back({"Learn the memory", Value(game_cfg, "memory_learn") == "on" ? "On" : "Off",
                    "On: a start that stands still with nothing on screen is told of more memory the next time (8992 MB, then 9600), for "
                    "a game that checks it at its start. Off (the default): Automatic is the loader's figure only. Turned off, what was "
                    "learned is forgotten.",
                    true});
    return rows;
}

void App::ChangeAdvanced(int row, int dir) {
    if (row == kAdvancedLearn) {
        // (off by default: on, a start that stands still with no picture is told of more memory the next time)
        const bool on = Value(game_cfg, "memory_learn") == "on";
        game_cfg["memory_learn"] = on ? "" : "on";
        if (on) {
            if (const Game* game = Selected()) {
                std::remove(OnCard(game->Folder() + "/told-learned").c_str());
            }
        }
        WriteGameCfg();
        return;
    }
    const char* key = row == kAdvancedMemory ? "memory" : "room";
    const std::string now = Value(game_cfg, key);
    if (dir == 0) {
        bool forgot = false;
        if (row == kAdvancedMemory) {
            if (const Game* game = Selected()) {
                forgot = std::remove(OnCard(game->Folder() + "/told-learned").c_str()) == 0;
            }
        }
        if (now.empty()) {
            if (forgot) {
                Notice("Memory: what was learned is forgotten");
            }
            return;
        }
        game_cfg[key].clear();
        Notice(std::string{row == kAdvancedMemory ? "Memory" : "Room"} + ": back to automatic");
    } else if (row == kAdvancedMemory) {
        // (from automatic, the first step is the console's own 8992; and 8992 is a stop on the way, off the steps of 128)
        if (now.empty()) {
            game_cfg[key] = std::to_string(kMemoryConsole);
        } else {
            const int v = Number(now, kMemoryConsole);
            std::string next = Step(now, dir, kMemoryLow, kMemoryHigh, kMemoryStep);
            const int n = Number(next, 0);
            if (!next.empty() && ((dir > 0 && v < kMemoryConsole && n > kMemoryConsole) || (dir < 0 && v > kMemoryConsole && n < kMemoryConsole))) {
                next = std::to_string(kMemoryConsole);
            }
            game_cfg[key] = next;
        }
    } else {
        game_cfg[key] = Step(now, dir, kRoomLow, kRoomHigh, kRoomStep);
    }
    WriteGameCfg();
}

void App::UpdateAdvanced(const Input& in) {
    if (in.b) {
        mode = Mode::Sheet;
        return;
    }
    if (in.up && advanced_cursor > 0) {
        --advanced_cursor;
    }
    if (in.down && advanced_cursor < 2) {
        ++advanced_cursor;
    }
    if (in.left) {
        ChangeAdvanced(advanced_cursor, -1);
    }
    if (in.right) {
        ChangeAdvanced(advanced_cursor, 1);
    }
    if (in.x) {
        ChangeAdvanced(advanced_cursor, 0);
    }
}

// ---------------------------------------------------------------------------------------------
// Slots of saved data

std::string App::SlotInUse() const {
    const std::string slot = Value(game_cfg, "save");
    return slot.empty() ? "default" : slot;
}

void App::LookAtSlots() {
    save_slots.assign(1, "default");
    if (const Game* game = Selected()) {
        const std::vector<std::string> more = SlotNames(*game);
        save_slots.insert(save_slots.end(), more.begin(), more.end());
    }
    // (a slot game.cfg names and nobody has made yet: the loader makes it when the game runs)
    if (std::find(save_slots.begin(), save_slots.end(), SlotInUse()) == save_slots.end()) {
        save_slots.push_back(SlotInUse());
    }
}

std::string App::NextSlotName() const {
    for (int n = 2;; ++n) {
        const std::string name = "slot " + std::to_string(n);
        const bool taken = std::any_of(save_slots.begin(), save_slots.end(), [&](const std::string& s) { return LowerCase(s) == name; });
        if (!taken) {
            return name;
        }
    }
}

std::vector<App::Row> App::SaveRows() {
    std::vector<Row> rows;
    const Game* game = Selected();
    if (!game) {
        return rows;
    }
    const std::string in_use = SlotInUse();
    for (const std::string& slot : save_slots) {
        const std::string folder = SlotDir(*game, slot);
        const bool there = IsFolder(folder);
        Row row;
        row.label = slot;
        row.check = slot == in_use;
        row.value = row.check ? "In use" : "";
        if (!there) {
            row.value += row.value.empty() ? "nothing saved yet" : ", nothing saved yet";
        }
        row.help = folder + "/";
        rows.push_back(std::move(row));
    }
    rows.push_back({"New empty slot", "A", "A slot with nothing saved in it: the game begins from nothing there."});
    rows.push_back({"Copy \"" + in_use + "\" into a new slot", "A", "A second copy of what is saved in the slot in use, to go on from here in two ways."});
    if (StartsLayered(*game)) {
        const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
        rows.push_back({"Use the game loader's saves", IsFolder(from) ? "A" : "none",
                        "Through LayeredFS a game keeps one save for each user (in this slot: " + SlotDir(*game, in_use) +
                            "/<user>/). This copies what the game loader saved (" + from + "/, from earlier versions of nx2-flow) into "
                            "the slot in use, for each user of the console. A save already there is kept beside it as <user>.before-copy."});
    }
    return rows;
}

std::string App::SlotDir(const Game& game, const std::string& slot) const {
    return StartsLayered(game) ? LayeredSlotFolder(game, slot) : SlotFolder(game, slot);
}

std::vector<std::string> App::SlotNames(const Game& game) const {
    if (!StartsLayered(game)) {
        return SaveSlots(game);
    }
    if (!game.Nx2Layered()) {
        return ListFolders(game.Folder() + "/lfs-saves");
    }
    // nx2-layered's folder: save-lfs-<N>, by N
    std::vector<std::string> out;
    for (const std::string& name : ListFolders(game.path)) {
        if (name.rfind("save-lfs-", 0) == 0 && name.size() > 9 && name.find('.') == std::string::npos) {
            out.push_back(name.substr(9));
        }
    }
    return out;
}

void App::UseLoaderSaves() {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string in_use = SlotInUse();
    const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
    const std::string to = SlotDir(*game, in_use);
    const auto users = Platform::Users();
    if (users.empty()) {
        Notice("The console's users can't be read", true);
        return;
    }
    std::string error;
    int done = 0;
    for (const auto& [id, name] : users) {
        const std::string mine = to + "/" + id;
        if (IsFolder(mine)) {
            RemoveFolder(mine + ".before-copy");
            std::rename(OnCard(mine).c_str(), OnCard(mine + ".before-copy").c_str());
        }
        if (!CopyFolder(from, mine, error)) {
            Notice("The copy for " + name + " stopped: " + error, true);
            return;
        }
        ++done;
    }
    LookAtSlots();
    Notice("The game loader's saves copied into \"" + in_use + "\" for " + Count(static_cast<std::size_t>(done), "user", "users"));
}

void App::BeginNewSlot(bool copy) {
    const std::string suggestion = NextSlotName();
    std::string typed;
    if (!Platform::AskText("Name of the new slot", suggestion, typed)) {
        // No name: the user backed out of the keyboard, or it couldn't be shown. Which of the
        // two can't be told, so it is asked rather than guessed.
        ask_name = suggestion;
        ask_copy = copy;
        PutQuestion(Ask::MakeSlot, "No name was given", "Make the slot as \"" + suggestion + "\"?", "Make it", "Cancel");
        return;
    }
    const std::string name = CleanSlotName(typed);
    if (name.empty()) {
        Notice("That name can't be used: letters, digits, spaces, - _ and . only, and not \"default\"", true);
        return;
    }
    const bool taken = std::any_of(save_slots.begin(), save_slots.end(), [&](const std::string& s) { return LowerCase(s) == LowerCase(name); });
    if (taken) {
        Notice("There is a slot of that name already", true);
        return;
    }
    MakeSlot(name, copy);
}

void App::MakeSlot(const std::string& name, bool copy) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string from = SlotDir(*game, SlotInUse()), to = SlotDir(*game, name);
    if (copy && IsFolder(from)) {
        copy_from = from;
        copy_to = to;
        copy_name = name;
        busy = "Copying the saved data of \"" + SlotInUse() + "\"...";
        return;
    }
    MakeFolders(to);
    if (!IsFolder(to)) {
        Notice("The card couldn't be written to", true);
        return;
    }
    LookAtSlots();
    for (std::size_t k = 0; k < save_slots.size(); ++k) {
        if (save_slots[k] == name) {
            saves_cursor = static_cast<int>(k);
        }
    }
    Notice(copy ? "\"" + name + "\" made, empty: there was nothing saved to copy yet. A uses it." : "\"" + name + "\" made. A uses it.");
}

void App::FinishCopy() {
    std::string error;
    const bool ok = CopyFolder(copy_from, copy_to, error);
    const std::string name = copy_name;
    copy_from.clear();
    copy_to.clear();
    copy_name.clear();
    busy.clear();
    LookAtSlots();
    for (std::size_t k = 0; k < save_slots.size(); ++k) {
        if (save_slots[k] == name) {
            saves_cursor = static_cast<int>(k);
        }
    }
    if (ok) {
        Notice("\"" + name + "\" made, a copy of \"" + SlotInUse() + "\". A uses it.");
    } else {
        Notice("The copy stopped: " + error, true);
    }
}

void App::UpdateSaves(const Input& in) {
    Game* game = Selected();
    const int slots = static_cast<int>(save_slots.size());
    const bool layered = game && StartsLayered(*game);
    const int count = slots + (layered ? 3 : 2);
    if (in.b || !game) {
        mode = Mode::Sheet;
        return;
    }
    if (in.a && layered && saves_cursor == slots + 2) {
        const std::string in_use = SlotInUse();
        const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
        if (!IsFolder(from)) {
            Notice("The game loader has saved nothing of this game", true);
        } else {
            PutQuestion(Ask::UseLoaderSaves, "Use the game loader's saves?",
                        "What the game loader saved (" + from + "/) is copied into the slot \"" + in_use +
                            "\" for each user of the console, to go on from there through LayeredFS. A save of a user already in the slot is "
                            "kept beside it as <user>.before-copy. The game loader's own stays as it is.",
                        "Copy them", "Back");
        }
        return;
    }
    if (in.up && saves_cursor > 0) {
        --saves_cursor;
    }
    if (in.down && saves_cursor < count - 1) {
        ++saves_cursor;
    }
    if (in.a) {
        if (saves_cursor < slots) {
            const std::string& slot = save_slots[saves_cursor];
            game_cfg["save"] = slot == "default" ? std::string{} : slot;
            if (WriteGameCfg()) {
                game->slot = game_cfg["save"];
                for (Game& in_library : library) { // (the library's own copy too: the views are made from it)
                    if (in_library.path == game->path) {
                        in_library.slot = game->slot;
                    }
                }
                Notice("The game now uses \"" + slot + "\"");
            }
        } else {
            BeginNewSlot(saves_cursor == slots + 1);
        }
    }
    if (in.x && saves_cursor < slots) {
        const std::string& slot = save_slots[saves_cursor];
        if (slot == "default") {
            Notice("The default slot isn't deleted from here", true);
        } else if (!IsFolder(SlotDir(*game, slot))) {
            Notice("There is nothing of \"" + slot + "\" on the card to delete", true);
        } else {
            ask_name = slot;
            PutQuestion(Ask::DeleteSlot, "Delete \"" + slot + "\"?",
                        "Everything saved in this slot is deleted from the card. It can't be brought back." +
                            std::string{slot == SlotInUse() ? " The game uses it now: it would go back to the default slot." : ""},
                        "Delete", "Keep it", true);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// The settings

std::vector<App::Row> App::SettingsRows() {
    std::vector<Row> rows;
    rows.push_back({"Games folder", games_folder,
                    "The folder of the card the games are in: NUP files, NSP files, and game folders unpacked for LayeredFS. A opens the "
                    "card's folders to pick one.",
                    false});
    rows.push_back({"Games from", source_pc ? "PC (network)" : source_usb ? "USB drive" : "SD card",
                    std::string{"Where the games listed are: the card's games folder, a USB drive, or a PC on the same network that "
                                "serves them with the nx2-flow companion (game folders: exefs/ and romfs.bin), read from there as "
                                "they run. Highly experimental, at your own risk. A USB drive or a PC needs the nx2 fork's kaiHEN "
                                "files on the card (hen/main and ro/main, with this release)."} +
                        (!SourceAllowed(1) || !SourceAllowed(2) ? " Now: this card's kaiHEN reads games from the SD card only." : "") +
                        ((source_usb || source_pc) && !usb_why.empty() ? " Now: " + usb_why + "." : ""),
                    true});
    if (source_pc) {
        std::string value = "No PC";
        std::string help = "How fast the PC serves this console, measured each time its games are listed, as a game reads: what "
                           "games may be run from it. Under " + SpeedText(kUsbTooSlow) + " is too slow for any game. A measures "
                           "it again.";
        if (usb_scanning) {
            value = "Measuring...";
        } else if (usb_speed.row > 0) {
            value = SpeedText(usb_speed.row) + (pc_wifi ? " (Wi-Fi)" : " (cable)");
            help = "Now: " + SpeedText(usb_speed.row) + (pc_wifi ? " over Wi-Fi. " : " over the cable. ") +
                   UsbSpeedVerdict(usb_speed.row) + " " + help;
        }
        rows.push_back({"PC speed", value, help, false});
    } else {
        std::string value = source_usb ? "No drive" : "Not in use";
        std::string help = "How fast the USB drive reads, measured each time it is opened: what games may be run from it. Games of "
                           "the first Switch are the ones advised from a USB drive; Switch 2 games are made for storage many "
                           "times faster, and from most drives they load slowly and may fail. Under " +
                           SpeedText(kUsbTooSlow) + " is too slow for any game. A measures it again.";
        if (usb_scanning) {
            value = "Measuring...";
        } else if (source_usb && usb_speed.row > 0) {
            const std::string link = UsbLinkName(usb_speed.packet);
            value = SpeedText(usb_speed.row) + (link.empty() ? "" : " (" + link + ")");
            help = "Now: " + SpeedText(usb_speed.row) + " in a row" +
                   (usb_speed.apart > 0 ? ", " + SpeedText(usb_speed.apart) + " at places apart" : "") + ". " +
                   UsbSpeedVerdict(usb_speed.row) + " " + help;
        }
        rows.push_back({"USB drive speed", value, help, false});
    }
    rows.push_back({"PC address", !pc_host.empty() ? pc_host : pc_found.empty() ? "Found by itself" : pc_found + " (found)",
                    "The PC that serves games (Games from: PC). Left to itself, the console asks the network which PC is "
                    "serving, each time the games are listed. A types an address instead, like 192.168.0.67 (with :port after "
                    "it when the companion says another than 28380); typing auto leaves it to itself again.",
                    false});
    std::string start_help = "Through LayeredFS: a game runs in place of a title installed on the console, with its own code and graphics, "
                             "as on its own console (kaiHEN 20261128.1 or later; a NUP file is unpacked once for it). With the game loader: "
                             "a NUP file runs as before. A game's options can say otherwise for it. ";
    start_help += lfs.usable ? "This kaiHEN has LayeredFS." : "Now: " + lfs.why;
    rows.push_back({"Start games", start_layered ? "Through LayeredFS" : "With the game loader", start_help, true});
    rows.push_back({"Whole RomFS", whole_romfs ? "On" : "Off", kWholeHelp, true});
    rows.push_back({"Style", styles.empty() ? std::string{"-"} : CurStyle().name,
                    "How the library looks and moves. Left and Right: the next style (L and R on the shelf too). A opens the "
                    "list of styles: the menu's own and yours (/nx2-flow/styles/), which of them L and R go through, and a copy "
                    "of one to start your own from.",
                    true});
    rows.push_back({"Covers", covers_shown ? "Shown" : "Hidden", "Hidden, every game shows the icon its own file has.", true});
    rows.push_back({"Cases", cases ? "On" : "Off", "Covers stand as cases with a side to them, or as flat pictures.", true});
    rows.push_back({"Theme", light ? "Light" : "Dark", "", true});
    const std::string status = Covers::Status();
    rows.push_back({"Download covers", Covers::Downloading() ? "Working..." : "A",
                    status.empty() ? std::string{"From GameTDB, for the games that covers/ids.txt has a code for. Needs internet access."} : status, false});
    rows.push_back({"Receive files from a computer", "A",
                    "Games and anything else, over the local network, from the program that sends to Toronja Transfer. The Receive button "
                    "on the shelf opens it too, in the styles that show one.",
                    false});
    rows.push_back({"Most the receiver takes", CapText(transfer_kbps),
                    "A card that chokes now and then is quicker at a pace it always keeps. No limit: as fast as the card writes.", true});
    rows.push_back({"Look for games again", "A", Count(games.size(), "game", "games") + " found in the games folder.", false});
    std::size_t dups = 0;
    std::uint64_t dup_size = 0;
    for (const Game& g : library) {
        for (const Game& d : g.dups) {
            ++dups;
            dup_size += d.size;
        }
    }
    rows.push_back({"Check for duplicates", dups ? Count(dups, "file", "files") + ", " + HumanSize(dup_size) : "none",
                    "NUP, NSP and game card files of games that are unpacked already for LayeredFS (here or in nx2-layered's /nx2/), "
                    "which LayeredFS doesn't need: marked and deleted at once.",
                    false});
    std::size_t files = 0;
    for (const Game& g : library) {
        files += (g.form == Game::Form::Nup || g.form == Game::Form::Nsp ? 1 : 0) + g.dups.size();
    }
    rows.push_back({"Extraction", Count(files, "file", "files"),
                    "The NUP, NSP and game card (XCI) files on the card: which are unpacked, which are in parts. Unpack one for "
                    "LayeredFS, cut it in parts for a card of the FAT32 kind or join its parts, or delete it.",
                    false});
    const std::string renderer_name = renderer == "gpu" ? "GPU" : renderer == "software" ? "Software" : "Automatic";
    std::string renderer_help = "What draws the menu, from the next time it opens. Automatic: the console's GPU (smoother, more games on "
                                "each side), unless it failed before; then software, as earlier versions. GPU: tried again even so. "
                                "Software: never the GPU. Now: ";
    renderer_help += gpu_now ? "the GPU." : "software" + (gpu_why_not.empty() ? std::string{"."} : " (" + gpu_why_not + ").");
    rows.push_back({"Renderer", renderer_name + (gpu_now ? "  (GPU now)" : "  (software now)"), renderer_help, true});
    rows.push_back({"Show frame rate", show_fps ? "On" : "Off", "How many frames a second the menu draws, in a corner.", true});
    rows.push_back({"Endless shelf", endless ? "On" : "Off",
                    "On: past the last game the first comes again, and the shelf goes round without end. Not in the styles "
                    "where that makes no sense (a pile).",
                    true});
    rows.push_back({"Views and folders", views.empty() ? std::string{"-"} : views[view].name,
                    "What the shelf shows (games, homebrew, both, or the ones you pick) and its folders. On the shelf: the left stick pressed in, "
                    "or the Views button.",
                    false});
    rows.push_back({"Back up a game card", "A",
                    "The game card in the slot, read as it is, into an XCI file or straight into a game folder for LayeredFS (with "
                    "the console's keys). Only for the console that owns the card.",
                    false});
    static const char* const kLevelNames[] = {"Off", "Low", "Medium", "High"};
    const std::string sound_help = sound_why.empty() ? std::string{} : " " + sound_why;
    rows.push_back({"Sounds", kLevelNames[std::clamp(sound_level, 0, 3)],
                    "The menu's sounds as it is used: moving, choosing, going back. A style may have its own." + sound_help, true});
    rows.push_back({"Music", kLevelNames[std::clamp(music_level, 0, 3)],
                    "The music of the styles that have one (a WAV file in the style's folder: none of the menu's own)." + sound_help, true});
    rows.push_back({"Button labels", show_labels ? "On" : "Off",
                    "The pad's button on the menu's buttons that have one (A, X, Y, L R...). A style can turn them off for itself.", true});
    rows.push_back({"Progress screens (advanced)", progress_screens ? "On" : "Off",
                    "What nx2-flow is doing while it puts back what a start moved (when it opens after a game) and while it puts a game "
                    "in place: on screen, instead of a black screen for some seconds. On by default; turning them off asks first.",
                    true});
    return rows;
}

void App::ChangeSetting(int row, int dir, bool press) {
    switch (row) {
    case kSetFolder:
        if (press) {
            OpenPicker();
        }
        return;
    case kSetSource:
        SetSource(press || dir > 0 ? (Source() + 1) % 3 : (Source() + 2) % 3, press || dir > 0 ? 1 : -1);
        break;
    case kSetUsbSpeed:
        if (press) {
            if (!source_usb && !source_pc) {
                Notice("Games from is the SD card: set it to USB drive or PC to measure one");
            } else if (!usb_scanning) {
                if (source_usb) {
                    Platform::UsbClose(); // (opened again: measured again)
                }
                StartUsbScan();
            }
        }
        return;
    case kSetPcHost:
        if (press) {
            std::string typed;
            if (Platform::AskText("The PC's address (auto: found by itself)", pc_host, typed)) {
                pc_host = typed == "auto" || typed == "Auto" || typed == "AUTO" ? std::string{} : typed;
                settings_changed = true;
                if (source_pc) {
                    StartUsbScan(); // (its games listed again, from there)
                }
            }
        }
        return;
    case kSetStart:
        start_layered = !start_layered;
        break;
    case kSetWhole:
        whole_romfs = !whole_romfs;
        break;
    case kSetShelf: {
        if (press) {
            OpenStyles();
            return;
        }
        StepStyle(dir);
        break;
    }
    case kSetCovers:
        covers_shown = !covers_shown;
        break;
    case kSetCases:
        cases = !cases;
        ApplyLook();
        break;
    case kSetTheme:
        light = !light;
        ApplyLook();
        made.clear();
        break;
    case kSetDownload:
        if (press) {
            std::vector<Game> all;
            for (const Game& g : library) {
                if (g.IsGame()) {
                    all.push_back(g);
                }
            }
            if (!Covers::StartDownload(all)) {
                const std::string said = Covers::Status();
                Notice(said, said.rfind("Every game", 0) != 0);
            }
        }
        return;
    case kSetTransfer:
        if (press) {
            OpenTransfer();
        }
        return;
    case kSetCap: {
        // The choice at or just under what is set, then one step: a number written by hand
        // that isn't one of the choices moves to the nearest.
        const int n = static_cast<int>(std::size(kCapChoices));
        int at = 0;
        for (int k = 0; k < n; ++k) {
            if (kCapChoices[k] <= transfer_kbps) {
                at = k;
            }
        }
        if (dir < 0 && kCapChoices[at] != transfer_kbps) {
            ++at; // (so that one step down lands on the choice just under)
        }
        transfer_kbps = kCapChoices[std::clamp(at + dir, 0, n - 1)];
        break;
    }
    case kSetDups:
        if (press) {
            OpenDups();
        }
        return;
    case kSetFiles:
        if (press) {
            OpenFiles();
        }
        return;
    case kSetRenderer: {
        static const char* const choices[] = {"auto", "gpu", "software"};
        int at = renderer == "gpu" ? 1 : renderer == "software" ? 2 : 0;
        at = (at + (dir < 0 ? 2 : 1)) % 3;
        renderer = choices[at];
        if (renderer == "gpu") {
            std::remove(OnCard("/nx2-flow/.gpu-failed").c_str()); // (tried again: a failure before is forgotten)
        }
        Notice("From the next time nx2-flow opens");
        break;
    }
    case kSetFps:
        show_fps = !show_fps;
        break;
    case kSetEndless:
        endless = !endless;
        break;
    case kSetViews:
        if (press) {
            OpenViews();
        }
        return;
    case kSetDump:
        if (press) {
            OpenDump();
        }
        return;
    case kSetLabels:
        show_labels = !show_labels;
        break;
    case kSetProgress:
        if (progress_screens) {
            PutQuestion(Ask::ProgressOff, "Turn the progress screens off?",
                        "Without them the screen stays black for some seconds when nx2-flow opens after a game (while it puts back what "
                        "the start moved) and when a game is put in place to start. It can look as if the console had stopped: it "
                        "hasn't. Turn them off?",
                        "Turn off", "Back", true);
            return;
        }
        progress_screens = true;
        break;
    case kSetSounds:
    case kSetMusic: {
        int& level = row == kSetSounds ? sound_level : music_level;
        level = press ? (level + 1) % 4 : std::clamp(level + (dir < 0 ? -1 : 1), 0, 3); // (A goes round)
        ApplySound();
        break;
    }
    case kSetRescan:
        if (press && (source_usb || source_pc)) {
            if (!usb_scanning) {
                if (source_usb) {
                    Platform::UsbClose(); // (the drive read again, on its thread: listed when that ends)
                }
                StartUsbScan();
            }
            return;
        }
        if (press) {
            std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
            Rescan();
            Notice(Count(games.size(), "game", "games") + " found");
        }
        return;
    default:
        return;
    }
    settings_changed = true;
}

void App::UpdateSettings(const Input& in) {
    const int count = static_cast<int>(SettingsRows().size());
    if (in.b || in.minus) {
        Finish();
        mode = Mode::Shelf;
        return;
    }
    if (in.up && settings_cursor > 0) {
        --settings_cursor;
    }
    if (in.down && settings_cursor < count - 1) {
        ++settings_cursor;
    }
    if (in.left) {
        ChangeSetting(settings_cursor, -1, false);
    }
    if (in.right) {
        ChangeSetting(settings_cursor, 1, false);
    }
    if (in.a) {
        ChangeSetting(settings_cursor, 1, true);
    }
}

void App::OpenPicker() {
    picker_path = IsFolder(games_folder) ? games_folder : std::string{};
    if (picker_path == "/") {
        picker_path.clear();
    }
    PickerLook();
    mode = Mode::Picker;
}

void App::PickerLook() {
    picker_folders = ListFolders(picker_path);
    // (a game here may be a whole file, a file in parts, or a folder of parts)
    picker_nups = CountGames(picker_path);
    picker_cursor = 0;
}

void App::UpdatePicker(const Input& in) {
    const int count = static_cast<int>(picker_folders.size());
    if (in.up && picker_cursor > 0) {
        --picker_cursor;
    }
    if (in.down && picker_cursor < count - 1) {
        ++picker_cursor;
    }
    if (in.a && picker_cursor < count) {
        picker_path += "/" + picker_folders[picker_cursor];
        PickerLook();
        return;
    }
    if (in.b) {
        if (picker_path.empty()) {
            mode = Mode::Settings;
        } else {
            const std::size_t slash = picker_path.rfind('/');
            const std::string left = picker_path.substr(slash + 1);
            picker_path.resize(slash);
            PickerLook();
            for (std::size_t k = 0; k < picker_folders.size(); ++k) {
                if (picker_folders[k] == left) {
                    picker_cursor = static_cast<int>(k);
                }
            }
        }
        return;
    }
    if (in.x) {
        games_folder = picker_path.empty() ? "/" : picker_path;
        SaveSettings();
        Rescan();
        mode = Mode::Settings;
        Notice(Count(games.size(), "game", "games") + " found in " + games_folder);
    }
}

// ---------------------------------------------------------------------------------------------
// Files from a computer

void App::OpenTransfer() {
    transfer_back = mode == Mode::Settings ? Mode::Settings : Mode::Shelf;
    Finish();
    Platform::StartNetwork();
    Transfer::Tuning tuning;
    tuning.block_kb = transfer_block_kb;
    tuning.queue = transfer_queue;
    tuning.kbps = transfer_kbps;
    tuning.rcvbuf_kb = transfer_rcvbuf_kb;
    tuning.split_mb = transfer_split_mb;
    Transfer::Start(tuning);
    Platform::KeepAwake(true);
    transfer_files_before = Transfer::Look().files;
    transfer_seen = 0;
    transfer_speed = 0.0f;
    transfer_since = 0.0f;
    address = Platform::Address();
    address_age = 0.0f;
    mode = Mode::Transfer;
}

void App::LeaveTransfer() {
    const std::uint32_t files = Transfer::Look().files - transfer_files_before;
    Transfer::Stop();
    Platform::KeepAwake(false);
    mode = transfer_back;
    if (files != 0) {
        // A game may be among what came, or a cover.
        Rescan();
        Notice(Count(files, "file", "files") + " moved; " + Count(games.size(), "game", "games") + " in the games folder");
    }
}

void App::UpdateTransfer(const Input& in, float dt) {
    address_age += dt;
    if (address_age > 2.0f) {
        address = Platform::Address();
        address_age = 0.0f;
    }
    const Transfer::State state = Transfer::Look();
    // The pace, over about a second: what the bar moved by, smoothed.
    transfer_since += dt;
    if (!state.busy) {
        transfer_seen = 0;
        transfer_speed = 0.0f;
        transfer_since = 0.0f;
    } else if (transfer_since >= 0.25f) {
        const std::uint64_t moved = state.done >= transfer_seen ? state.done - transfer_seen : state.done;
        const float now = static_cast<float>(moved) / transfer_since;
        transfer_speed = transfer_speed == 0.0f ? now : transfer_speed + (now - transfer_speed) * 0.3f;
        transfer_seen = state.done;
        transfer_since = 0.0f;
    }
    if (in.b || in.zl) {
        if (state.busy) {
            PutQuestion(Ask::LeaveTransfer, "A file is on its way", "Leaving stops it. What has arrived of that file is deleted.", "Stop and leave",
                        "Stay", true);
        } else {
            LeaveTransfer();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing

void App::Draw(Canvas& c) {
    hits.clear();
    if (mode == Mode::Transfer) {
        // (no shelf behind this one: drawing it would take time from the threads at work)
        DrawBackdrop(c);
        DrawTransfer(c);
    } else {
        DrawShelfScreen(c);
        switch (mode) {
        case Mode::Sheet:
            DrawSheet(c);
            break;
        case Mode::Advanced:
            DrawAdvanced(c);
            break;
        case Mode::Saves:
            DrawSaves(c);
            break;
        case Mode::Settings:
            DrawSettings(c);
            break;
        case Mode::Picker:
            DrawSettings(c);
            DrawPicker(c);
            break;
        case Mode::LogViewer:
            DrawLogViewer(c);
            break;
        case Mode::Health:
            DrawHealth(c);
            break;
        case Mode::Unpack:
            DrawUnpack(c);
            break;
        case Mode::PickGame:
            DrawPickGame(c);
            break;
        case Mode::PickFolder:
            DrawPickFolder(c);
            break;
        case Mode::Dups:
            DrawDups(c);
            break;
        case Mode::Files:
            DrawFiles(c);
            break;
        case Mode::Cutting:
            DrawCutting(c);
            break;
        case Mode::Styles:
            DrawStyles(c);
            break;
        case Mode::Views:
            DrawViews(c);
            break;
        case Mode::Place:
            DrawPlace(c);
            break;
        default:
            break;
        }
    }
    if (ask != Ask::None) {
        DrawAsk(c);
    }
    DrawPressed(c);
    if (!busy.empty()) {
        DrawBusy(c);
    }
    DrawNotice(c);
    DrawCursor(c);
    if (show_fps) {
        const std::string text = std::to_string(static_cast<int>(frame_rate + 0.5f)) + " fps" + (gpu_now ? "  GPU" : "  software");
        const int w = font.Measure(text, 15);
        c.FillRoundRect(c.Width() - w - 40, 60, w + 16, 24, 8, WithAlpha(kColBg, 0xC0));
        font.Draw(c, c.Width() - w - 32, 77, text, 15, kColAccent);
    }
}

void App::DrawBackdrop(Canvas& c) {
    FillGradientV(c, 0, 0, c.Width(), c.Height(), kColShelfTop, kColShelfHorizon);
}

void App::DrawShelfScreen(Canvas& c) {
    const int W = c.Width(), H = c.Height();
    const int count = static_cast<int>(games.size());

    ShelfView shelf;
    shelf.x = 0;
    shelf.y = 58;
    shelf.w = W;
    shelf.h = H - 58 - 164;
    shelf.style = NativeStyle();
    shelf.position = position;
    shelf.loop = ShelfLoops();
    shelf.chosen = selected + lap * count;
    if (Arranged() && slots_for != CurStyle().id + "|" + ViewKey() + "|" + std::to_string(games.size())) {
        MakeSlots(); // (the first time this style is drawn, or after the games changed)
    }
    if (Arranged() && !slots.empty()) {
        // (an empty place selected: no game is)
        shelf.chosen = slot_sel < static_cast<int>(slots.size()) && slots[slot_sel] >= 0 && carry < 0 ? slots[slot_sel] : -1;
    }
    shelf.count = count;
    shelf.flip = flip;
    shelf.time = time;

    // Backdrop: a wall that brightens towards the horizon, then a floor that takes the
    // reflections and falls away into the bottom of the screen.
    const int floor = static_cast<int>(ShelfFloorY(shelf));
    Style* look = styles.empty() ? nullptr : &CurStyle();
    std::shared_ptr<const Covers::Art> hero; // (the selected game's cover, for a style's background)
    if (look && count > 0 && covers_shown) {
        int one = 1;
        hero = Covers::Get(games[selected], one);
    }
    StyleSelected sel;
    if (count > 0) {
        sel.cover = hero ? &hero->image : nullptr;
        sel.id = games[selected].id;
        sel.name = games[selected].title;
    }
    if (!look || !DrawStyleBackground(c, *look, time, static_cast<float>(floor), sel)) {
        FillGradientV(c, 0, 0, W, floor, kColShelfTop, kColShelfHorizon);
        FillGradientV(c, 0, floor, W, H - floor, kColFloorNear, kColFloorFar);
    }

    // (a style's pixel font: for the shelf's own text, not the screens over it)
    font.pixel = look ? look->pixel_font : 0;
    if (look) {
        // its own boxes and pictures, then its words: drawn under the games
        for (Style::Panel& p : look->panels) {
            if (p.shadow) {
                FillRoundRectShaded(c, p.x + 2, p.y + 4, p.w, p.h, p.radius, 0x18000000u, 0x30000000u);
            }
            if (p.kind == "image") {
                if (const Image* img = StylePicture(*look, p.file, p.img, p.loaded)) {
                    if (GpuSink* gpu = GpuFor(c)) {
                        gpu->Picture(*img, p.x, p.y, p.x + p.w, p.y + p.h, 0, 0, 1, 1, p.alpha);
                    } else {
                        Image scaled;
                        scaled.w = static_cast<int>(p.w), scaled.h = static_cast<int>(p.h);
                        for (int yy = 0; yy < scaled.h; ++yy) {
                            for (int xx = 0; xx < scaled.w; ++xx) {
                                const u32 px = img->px[static_cast<std::size_t>(yy * img->h / scaled.h) * img->w + xx * img->w / scaled.w];
                                c.Blend(static_cast<int>(p.x) + xx, static_cast<int>(p.y) + yy, px | 0xFF000000u,
                                        static_cast<u8>(((px >> 24) & 0xFF) * p.alpha));
                            }
                        }
                    }
                }
                continue;
            }
            FillRoundRectShaded(c, p.x, p.y, p.w, p.h, p.radius, p.top, p.bottom);
            if (p.kind == "battery") {
                const int pct = std::clamp(Platform::Battery(), 0, 100);
                const float bw = p.w * 0.36f, bh = p.h * 0.30f, bx = p.x + (p.w - bw) / 2, by = p.y + p.h * 0.16f;
                c.FillRoundRect(static_cast<int>(bx), static_cast<int>(by), static_cast<int>(bw), static_cast<int>(bh), 3, kColTextDim);
                c.FillRoundRect(static_cast<int>(bx + 2), static_cast<int>(by + 2), static_cast<int>(bw - 4), static_cast<int>(bh - 4), 2,
                                kColSurfaceHi);
                c.FillRect(static_cast<int>(bx + 3), static_cast<int>(by + 3), static_cast<int>((bw - 6) * pct / 100), static_cast<int>(bh - 6),
                           pct <= 15 ? kColError : MakeColor(76, 200, 72));
                c.FillRect(static_cast<int>(bx + bw), static_cast<int>(by + bh * 0.3f), 3, static_cast<int>(bh * 0.4f), kColTextDim);
            }
        }
        for (const Style::Text& tx : look->texts) {
            if (tx.blink > 0.0f && std::fmod(time, tx.blink) > tx.blink * 0.6f) {
                continue;
            }
            const std::string text = StyleWords(tx.text);
            const int tw = font.Measure(text, tx.size);
            const int x = tx.x < 0 ? (W - tw) / 2 : tx.align == "center" ? tx.x - tw / 2 : tx.align == "right" ? tx.x - tw : tx.x;
            font.Draw(c, x, tx.y, text, tx.size, tx.color ? tx.color : kColText);
        }
        if (look->show_battery) {
            if (const int pct = Platform::Battery(); pct >= 0) {
                const std::string b = std::to_string(pct) + "%";
                const int bx = look->battery_x, by = look->battery_y;
                const int bw = 34, bh = 16;
                c.FillRoundRect(bx, by - bh, bw, bh, 3, kColTextDim);
                c.FillRoundRect(bx + 2, by - bh + 2, bw - 4, bh - 4, 2, kColBg);
                c.FillRect(bx + 3, by - bh + 3, (bw - 6) * std::clamp(pct, 0, 100) / 100, bh - 6, pct <= 15 ? kColError : kColText);
                c.FillRect(bx + bw, by - bh + 5, 3, bh - 10, kColTextDim);
                font.Draw(c, bx + bw + 10, by, b, look->battery_size, kColText);
            }
        }
    }
    // Top line: the menu on the left, subtle host summary in the middle, library position on the right.
    if ((!look || look->show_header) && (open_group.empty() || (look && !look->folder_title))) {
        font.Draw(c, 28, 40, kName, 24, kColText);
        if (!views.empty()) {
            const std::string where = views[view].name + (open_group.empty() ? "" : "  /  " + open_group);
            font.Draw(c, 28 + font.Measure(kName, 24) + 16, 40, where, 17, kColTextDim);
        }
    }
    int right_edge = W - 28;
    if (count > 0 && (!look || look->show_counter)) {
        const std::string counter = std::to_string(selected + 1) + " of " + std::to_string(count);
        const int cw = font.Measure(counter, 17);
        font.Draw(c, W - 28 - cw, 38, counter, 17, kColTextDim);
        right_edge = W - 28 - cw - 28;
    }
    if (look && look->show_clock) {
        const std::time_t now = std::time(nullptr);
        char clock[16] = "";
        if (const std::tm* tm = std::localtime(&now)) {
            std::strftime(clock, sizeof clock, "%H:%M", tm);
        }
        const int cw = font.Measure(clock, look->clock_size);
        font.Draw(c, look->clock_x < 0 ? (W - cw) / 2 : look->clock_x, look->clock_y, clock, look->clock_size, kColText);
    }
    if (mode == Mode::Shelf && (!look || look->show_host)) {
        if (const std::string host_line = FormatHostSummary(host); !host_line.empty()) {
            const int left_edge = 28 + font.Measure(kName, 24) + 28;
            const int room = right_edge - left_edge;
            if (room > 160) {
                const std::string shown = font.Truncate(host_line, 15, room);
                const int hw = font.Measure(shown, 15);
                const int hx = std::clamp((W - hw) / 2, left_edge, right_edge - hw);
                font.Draw(c, hx, 38, shown, 15, HostNeedsWarning(host) ? kColWarnText : kColTextDim);
            }
        }
    }

    const int radius = 30;
    const int bar_y = H - 22 - radius;
    if (count == 0) {
        const bool all_games = views.empty() || (views[view].source == "games" && open_group.empty());
        const char* lines[] = {usb_scanning ? (source_pc ? "Looking for the PC's games..." : "Reading the USB drive...") : all_games ? "No games here yet" : "Nothing in this view",
                               nullptr, nullptr, nullptr};
        const std::string where = all_games ? "Put NUP files in " + games_folder + " on the card,"
                                            : std::string{"The left stick pressed in, or the Views button, shows another view;"};
        const std::string or_else = all_games ? "or pick another folder in Settings." : "Settings > Views and folders changes them.";
        const std::string by_network = all_games ? "Settings > Receive files takes them from a computer, over the local network." : "";
        lines[1] = where.c_str();
        lines[2] = or_else.c_str();
        lines[3] = by_network.c_str();
        int y = H / 2 - 64;
        for (int k = 0; k < 4; ++k) {
            const int size = k == 0 ? 28 : 19;
            font.Draw(c, (W - font.Measure(lines[k], size)) / 2, y, lines[k], size, k == 0 ? kColText : kColTextDim);
            y += k == 0 ? 44 : 28;
        }
    } else {
        // What the shelf shows of each game: its cover when there is one and covers are shown,
        // the icon its file has otherwise. A few are decoded a frame, so a new library doesn't
        // stall the menu; what isn't ready yet shows as a case with the game's name.
        int budget = 2;
        std::vector<std::shared_ptr<const Covers::Art>> held; // (kept until the frame is drawn)
        const auto get = [&](int index) {
            ShelfItem item;
            Game& game = games[index];
            if (covers_shown) {
                if (auto art = Covers::Get(game, budget)) {
                    item.cover = &art->image;
                    item.full_wrap = art->full_wrap;
                    held.push_back(std::move(art));
                }
            }
            LoadIcon(game, budget);
            if (!game.icon.empty()) {
                item.icon = &game.icon;
                item.icon_size = game.icon_size;
            }
            if (!item.cover && (game.icon_tried || game.id.empty())) {
                item.cover = MadeCover(game); // (a case of its own, from its icon and its name)
            }
            item.title = game.title;
            item.publisher = game.publisher;
            item.badge = game.version;
            if (!game.version.empty()) {
                item.back_text.push_back("Version " + game.version);
            }
            if (!game.note.empty()) {
                item.back_text.push_back(game.note);
            }
            if (!game.id.empty()) {
                item.back_text.push_back("Title " + game.id);
                item.back_text.push_back("Saved data: " + (game.slot.empty() ? std::string{"default"} : game.slot));
            }
            item.back_text.push_back(game.file);
            // (a file cut in parts, for a card that takes none of 4 GB or more: the size is of them all)
            item.back_text.push_back(HumanSize(game.size) + (game.parts.size() > 1 ? " in " + std::to_string(game.parts.size()) + " parts" : ""));
            if (!game.error.empty()) {
                item.back_text.push_back("Can't be started: " + game.error);
            }
            return item;
        };
        // (the menu's own drawing of a built-in style when it draws in software; else the style's layout.js)
        const bool native = NativeStyle() != ShelfStyle::Count && !gpu_now && !force_scripts && !pointer_on;
        if (native || !DrawStyleShelf(c, shelf, get)) {
            DrawShelf(c, font, shelf, get);
        }

        // Title block, centred under the shelf.
        const bool on_empty = Arranged() && !slots.empty() && carry < 0 && slots[slot_sel] < 0;
        const Game& game = games[selected];
        const int text_w = W - 2 * 220;
        const int title_size = look ? look->title_size : 28, sub_size = look ? look->subtitle_size : 17;
        const int title_y = look ? (look->title_y < 0 ? H + look->title_y : look->title_y) : H - 126;
        const int sub_y = look ? (look->subtitle_y < 0 ? H + look->subtitle_y : look->subtitle_y) : H - 100;
        const std::string title = font.Truncate(game.title, title_size, text_w);
        if (carry >= 0) {
            const std::string moving = "Moving " + games[slots[carry]].title + ": A puts it here, B leaves it where it was";
            font.Draw(c, (W - font.Measure(moving, 19)) / 2, title_y, moving, 19, kColAccent);
        } else if (on_empty) {
            const char* empty = "An empty place: hold A on a game to move it";
            font.Draw(c, (W - font.Measure(empty, 19)) / 2, title_y, empty, 19, kColTextDim);
        } else if (!look || look->show_title) {
            const u32 tcolor = look && look->title_color ? look->title_color : kColText;
            const std::string talign = look ? look->title_align : std::string{"center"};
            const int tx = look && look->title_x >= 0 ? look->title_x : W / 2;
            std::vector<std::string> lines{title};
            if (look && look->title_width > 0 && look->title_lines > 1) {
                lines = WrapLines(font, game.title, title_size, look->title_width);
                if (static_cast<int>(lines.size()) > look->title_lines) {
                    lines.resize(static_cast<std::size_t>(look->title_lines));
                    lines.back() = font.Truncate(lines.back() + "...", title_size, look->title_width);
                }
            }
            int ly = title_y;
            for (const std::string& l : lines) {
                const int lw = font.Measure(l, title_size);
                const int lx = talign == "left" ? tx : talign == "right" ? tx - lw : tx - lw / 2;
                font.Draw(c, lx, ly, l, title_size, tcolor);
                ly += title_size * 6 / 5;
            }
        }
        std::string under = game.publisher;
        if (!game.version.empty()) {
            under += (under.empty() ? "" : "   ") + std::string{"v"} + game.version;
        }
        if (!game.slot.empty()) {
            under += (under.empty() ? "" : "   ") + std::string{"Saved data: "} + game.slot;
        }
        if (!game.error.empty()) {
            under = "Can't be started: " + game.error;
        }
        under = font.Truncate(under, sub_size, text_w);
        if ((!look || look->show_subtitle) && !on_empty && carry < 0) {
            const int sw = font.Measure(under, sub_size);
            const int sx = look && look->subtitle_x >= 0 ? look->subtitle_x : W / 2;
            const std::string salign = look ? look->subtitle_align : std::string{"center"};
            const u32 scolor = !game.error.empty() ? kColError : look && look->subtitle_color ? look->subtitle_color : kColTextDim;
            font.Draw(c, salign == "left" ? sx : salign == "right" ? sx - sw : sx - sw / 2, sub_y, under, sub_size, scolor);
        }

        if (mode == Mode::Shelf && (!look || look->show_pills)) {
            // (the style says which buttons are shown, and their words: what each does stays the menu's)
            struct Pill {
                std::string hint;
                std::string label;
                std::string action;
            };
            static const std::pair<const char*, std::pair<const char*, const char*>> kActions[] = {
                {"play", {"A", "Play"}}, {"flip", {"X", "Flip"}}, {"options", {"Y", "Options"}},
                {"start_settings", {"ZR", "Start settings"}}, {"shelf", {"L R", "Style"}}, {"style", {"L R", "Style"}}, {"settings", {"-", "Settings"}},
                {"transfer", {"ZL", "Receive"}}, {"exit", {"+", "Exit"}}, {"views", {"V", "Views"}}, {"dump", {"D", "Back up a card"}},
                {"extraction", {"E", "Extraction"}}, {"source", {"@source", "SD / USB / PC"}}};
            std::vector<Pill> pills;
            if (look && !look->pills.empty()) {
                for (const StylePill& sp : look->pills) {
                    for (const auto& [action, hl] : kActions) {
                        if (sp.action == action) {
                            pills.push_back({hl.first, sp.label.empty() ? hl.second : sp.label, action});
                        }
                    }
                }
            } else {
                pills = {{"A", "Play", "play"},          {"X", "Flip", "flip"},      {"Y", "Options", "options"},
                         {"ZR", "Start settings", "start_settings"}, {"L R", "Style", "shelf"}, {"V", "Views", "views"}};
            }
            // (no button's name on them: the pad moves onto them, A does their work)
            int total = 0;
            for (const Pill& p : pills) {
                total += PillWidth(font, Labels() ? KeyFor(p.action) : std::string{}, p.label) + 10;
            }
            int px = (W - (total - 10)) / 2;
            for (const Pill& p : pills) {
                const std::string key = Labels() ? KeyFor(p.action) : std::string{};
                const int pw = PillWidth(font, key, p.label);
                const bool lit = Focused(px + pw / 2.0f, static_cast<float>(bar_y));
                DrawPill(c, font, px, bar_y - 17, key, p.label, lit);
                AddButtonHit(static_cast<float>(px), static_cast<float>(bar_y - 17), static_cast<float>(px + pw), static_cast<float>(bar_y + 17), p.hint);
                px += pw + 10;
            }
        }
    }
    if (look && !look->button_row.empty()) {
        // a style's row of round buttons: each a button's own work, the button's name on it
        static const struct {
            const char* name;
            Icon icon;
            const char* hint;
        } kRow[] = {{"settings", Icon::Gear, "-"},        {"transfer", Icon::Link, "ZL"}, {"style", Icon::Shelf, "L R"},
                    {"options", Icon::Info, "Y"},         {"start_settings", Icon::Check, "ZR"}, {"flip", Icon::Flip, "X"},
                    {"exit", Icon::Power, "+"},           {"shelf", Icon::Shelf, "L R"}, {"play", Icon::Check, "A"},
                    {"views", Icon::Search, "V"},         {"dump", Icon::Refresh, "D"},
                    {"extraction", Icon::More, "E"},     {"source", Icon::Refresh, "@source"}};
        const int n = static_cast<int>(look->button_row.size());
        int bx = W / 2 - (n - 1) * look->button_row_gap / 2;
        for (const std::string& name : look->button_row) {
            for (const auto& b : kRow) {
                if (name == b.name) {
                    DrawRoundButton(c, font, b.icon, bx, look->button_row_y, 34, Labels() ? KeyFor(name) : std::string{},
                                    Focused(static_cast<float>(bx), static_cast<float>(look->button_row_y)));
                    AddButtonHit(static_cast<float>(bx - 34), static_cast<float>(look->button_row_y - 34), static_cast<float>(bx + 34),
                                 static_cast<float>(look->button_row_y + 34), b.hint);
                }
            }
            bx += look->button_row_gap;
        }
    }
    if (look) {
        // the style's own buttons, where it put them
        static const struct {
            const char* name;
            Icon icon;
        } kIcons[] = {{"gear", Icon::Gear}, {"power", Icon::Power}, {"link", Icon::Link}, {"info", Icon::Info}, {"shelf", Icon::Shelf},
                      {"flip", Icon::Flip}, {"check", Icon::Check}, {"search", Icon::Search}, {"refresh", Icon::Refresh},
                      {"back", Icon::Back}, {"left", Icon::Left}, {"right", Icon::Right}, {"mail", Icon::Mail},
                      {"play", Icon::Play}, {"user", Icon::User}, {"warning", Icon::Warning}, {"more", Icon::More}};
        for (Style::Button& b : look->buttons) {
            const float bw = b.w > 0 ? b.w : b.size, bh = b.h > 0 ? b.h : b.size;
            const float half = std::min(bw, bh) / 2, hw = bw / 2, hh = bh / 2;
            hits.push_back({b.x - hw, b.y - hh, b.x + hw, b.y + hh, -1, -1, b.action});
            const float r = b.shape == "circle" ? half : b.shape == "rounded" ? std::min(bw, bh) * 0.24f : 2.0f;
            if (Focused(b.x, b.y)) {
                FillRoundRectShaded(c, b.x - hw - 5, b.y - hh - 5, bw + 10, bh + 10, r + 5, kColAccent, kColAccent);
            }
            if (b.shadow) {
                FillRoundRectShaded(c, b.x - hw + 1, b.y - hh + 3, bw, bh, r, 0x22000000u, 0x22000000u);
            }
            if (b.ring != 0u && b.ring_width > 0.0f) {
                const float rw = b.ring_width;
                FillRoundRectShaded(c, b.x - hw - rw, b.y - hh - rw, bw + 2 * rw, bh + 2 * rw, r + rw, b.ring, b.ring);
            }
            FillRoundRectShaded(c, b.x - hw, b.y - hh, bw, bh, r, b.background, b.background);
            if (const Image* img = StylePicture(*look, b.file, b.img, b.loaded)) {
                const float in = b.size * 0.14f;
                if (GpuSink* gpu = GpuFor(c)) {
                    gpu->Picture(*img, b.x - half + in, b.y - half + in, b.x + half - in, b.y + half - in, 0, 0, 1, 1, 1.0f);
                } else {
                    c.BlitIcon(img->px, img->w, static_cast<int>(b.x - half + in), static_cast<int>(b.y - half + in), static_cast<int>(b.size - 2 * in));
                }
            } else {
                const bool words = !b.text.empty();
                for (const auto& ic : kIcons) {
                    if (b.icon == ic.name) {
                        DrawIcon(c, ic.icon, b.x, words ? b.y - b.size * 0.12f : b.y, b.size * (words ? 0.40f : 0.56f), b.color);
                    }
                }
            }
            if (!b.text.empty()) {
                const std::string said = StyleWords(b.text);
                const int ts = static_cast<int>(b.text_size);
                const bool under = (!b.icon.empty() || !b.file.empty()) && bw <= bh * 1.5f;
                font.Draw(c, static_cast<int>(b.x) - font.Measure(said, ts) / 2,
                          static_cast<int>(under ? b.y + bh * 0.32f : b.y + ts * 0.36f), said, ts, b.color);
            }
            if (const std::string key = b.hint && Labels() ? KeyFor(b.action) : std::string{}; !key.empty()) {
                // (the pad's button that does its work, on a small badge)
                const int tw = std::max(22, font.Measure(key, 14) + 12);
                c.FillRoundRect(static_cast<int>(b.x + hw - tw + 6), static_cast<int>(b.y - hh - 8), tw, 20, 10, kColBadge);
                font.Draw(c, static_cast<int>(b.x + hw - tw + 6 + (tw - font.Measure(key, 14)) / 2), static_cast<int>(b.y - hh + 7), key, 14,
                          kColText);
            }
        }
    }
    if (look && look->start_hint && mode == Mode::Shelf && count > 0) {
        const int pw = PillWidth(font, "A", "Start");
        DrawPill(c, font, W - 40 - pw, bar_y - 17, "", "Start", Focused(W - 40 - pw / 2.0f, static_cast<float>(bar_y)));
        AddButtonHit(static_cast<float>(W - 40 - pw), static_cast<float>(bar_y - 17), static_cast<float>(W - 40), static_cast<float>(bar_y + 17), "A");
    }
    font.pixel = 0;
    if (look && !look->show_corners && mode == Mode::Shelf) {
        // (a style that hides the corners and has no button for one of these: a small one of the menu's, up on the right)
        static const struct {
            const char* action;
            Icon icon;
            const char* hint;
        } kNeeded[] = {{"exit", Icon::Power, "+"}, {"settings", Icon::Gear, "-"}, {"options", Icon::Info, "Y"}};
        int nx = W - 40;
        for (const auto& need : kNeeded) {
            const bool has = std::any_of(hits.begin(), hits.end(), [&](const Hit& h) { return h.action == need.action; });
            if (!has) {
                DrawRoundButton(c, font, need.icon, nx, 96, 20, "", Focused(static_cast<float>(nx), 96.0f));
                AddButtonHit(static_cast<float>(nx - 20), 76.0f, static_cast<float>(nx + 20), 116.0f, need.hint);
                nx -= 52;
            }
        }
    }
    if (mode == Mode::Shelf && !open_group.empty() && (!look || look->folder_title)) {
        // an open folder: its name, and an arrow back out of it (A on it, a tap, or B)
        const int size = look ? look->folder_size : 24;
        const int fx = look ? look->folder_x : 32, fy = look ? look->folder_y : 30;
        const u32 color = look && look->folder_color ? look->folder_color : kColText;
        const u32 back = look && look->folder_background ? look->folder_background : kColSurface;
        const std::string name = font.Truncate(open_group, size, 640);
        const int h = size + 20, pad = 14, arrow = size;
        const int w = pad + arrow + 12 + font.Measure(name, size) + pad + (Labels() ? font.Measure("B", 14) + 22 : 0);
        const float cx = fx + w / 2.0f, cy = fy + h / 2.0f;
        const bool lit = Focused(cx, cy);
        if (lit) {
            FillRoundRectShaded(c, fx - 4.0f, fy - 4.0f, w + 8.0f, h + 8.0f, h / 2.0f + 4, kColAccent, kColAccent);
        }
        FillRoundRectShaded(c, static_cast<float>(fx), static_cast<float>(fy), static_cast<float>(w), static_cast<float>(h), h / 2.0f, back, back);
        DrawIcon(c, Icon::Back, fx + pad + arrow / 2.0f, cy, arrow * 0.9f, color);
        font.Draw(c, fx + pad + arrow + 12, static_cast<int>(cy + size * 0.36f), name, size, color);
        if (Labels()) {
            const int kx = fx + w - pad - font.Measure("B", 14) - 10;
            c.FillRoundRect(kx, static_cast<int>(cy) - 10, font.Measure("B", 14) + 10, 20, 10, kColBadge);
            font.Draw(c, kx + 5, static_cast<int>(cy) + 5, "B", 14, kColText);
        }
        hits.push_back({static_cast<float>(fx), static_cast<float>(fy), static_cast<float>(fx + w), static_cast<float>(fy + h), -1, -1, "back"});
    }
    // The bar's corners: the settings and the receiver on the left, the way out on the right.
    if (!look || look->show_corners) {
        DrawRoundButton(c, font, Icon::Gear, 26 + radius, bar_y, radius, "",
                        mode == Mode::Settings || mode == Mode::Picker || Focused(26.0f + radius, static_cast<float>(bar_y)));
        DrawRoundButton(c, font, Icon::Link, 26 + radius + 2 * radius + 22, bar_y, radius, "", Focused(26.0f + 3 * radius + 22, static_cast<float>(bar_y)));
        DrawRoundButton(c, font, Icon::Power, W - 26 - radius, bar_y, radius, "", Focused(static_cast<float>(W - 26 - radius), static_cast<float>(bar_y)));
        AddButtonHit(26.0f, static_cast<float>(bar_y - radius), 26.0f + 2 * radius, static_cast<float>(bar_y + radius), "-");
        AddButtonHit(26.0f + 2 * radius + 22, static_cast<float>(bar_y - radius), 26.0f + 4 * radius + 22, static_cast<float>(bar_y + radius), "ZL");
        AddButtonHit(static_cast<float>(W - 26 - 2 * radius), static_cast<float>(bar_y - radius), static_cast<float>(W - 26),
                     static_cast<float>(bar_y + radius), "+");
    }
}

// ---------------------------------------------------------------------------------------------
// The views screen (Settings > Views and folders) and the place screen (a game's or program's views and folders)

namespace {
const char* const kSources[] = {"games", "switch2", "switch1", "homebrew", "all", "picks"};
const char* SourceName(const std::string& s) {
    return s == "games"      ? "All games"
           : s == "switch2"  ? "This console's games"
           : s == "switch1"  ? "The earlier console's games"
           : s == "homebrew" ? "Homebrew programs"
           : s == "all"      ? "Games and homebrew"
                             : "The ones you pick";
}
} // namespace

void App::OpenViews() {
    views_cursor = view;
    mode = Mode::Views;
}

void App::UpdateViews(const Input& in) {
    // rows: each view, then "New view", then each folder of the view in use, then "New folder"
    const int nv = static_cast<int>(views.size());
    const int nf = views.empty() ? 0 : static_cast<int>(views[view].folders.size());
    const int count = nv + 1 + nf + 1;
    if (in.b) {
        SaveViews();
        mode = Mode::Settings;
        return;
    }
    if (in.up && views_cursor > 0) {
        --views_cursor;
    }
    if (in.down && views_cursor < count - 1) {
        ++views_cursor;
    }
    const int k = views_cursor;
    if (k < nv) {
        ViewDef& v = views[k];
        if (in.left || in.right) {
            int at = 0;
            for (int s = 0; s < 6; ++s) {
                if (v.source == kSources[s]) {
                    at = s;
                }
            }
            v.source = kSources[(at + (in.left ? 5 : 1)) % 6];
            if (k == view) {
                BuildView();
            }
        }
        if (in.a) {
            view = k;
            open_group.clear();
            BuildView();
            settings_changed = true;
            Notice("View: " + v.name);
        }
        if (in.y) {
            // (this view's own style: the one in use now, or none again)
            v.style = v.style.empty() && !styles.empty() ? CurStyle().id : std::string{};
            Notice(v.style.empty() ? "This view uses the menu's style" : "This view uses " + CurStyle().name);
        }
        if (in.x && nv > 1) {
            views.erase(views.begin() + k);
            view = std::min(view, static_cast<int>(views.size()) - 1);
            views_cursor = std::min(views_cursor, static_cast<int>(views.size()) - 1);
            BuildView();
            Notice("View deleted (the games and programs themselves stay)");
        }
    } else if (k == nv && in.a) {
        std::string name;
        if (Platform::AskText("The new view's name", "", name)) {
            views.push_back({name, "picks", {}, {}, {}});
            Notice("A game's or program's options (Options on the shelf) put it in this view");
        }
    } else if (k > nv && k <= nv + nf && !views.empty()) {
        if (in.left || in.right) {
            ViewDef::Folder& fo = views[view].folders[k - nv - 1];
            const int n = static_cast<int>(std::size(kFolderColors));
            int at = 0;
            for (int c2 = 0; c2 < n; ++c2) {
                if (FolderColorOf(fo.color) == kFolderColors[c2].rgb) {
                    at = c2;
                }
            }
            fo.color = kFolderColors[(at + (in.left ? n - 1 : 1)) % n].name;
            SaveViews();
            BuildView(Selected() ? Selected()->path : std::string{});
        }
        if (in.a) {
            open_group = views[view].folders[k - nv - 1].name;
            BuildView();
            mode = Mode::Shelf;
            SaveViews();
        }
        if (in.x) {
            views[view].folders.erase(views[view].folders.begin() + (k - nv - 1));
            open_group.clear();
            BuildView();
            Notice("Folder deleted (what was in it is back at the view's top)");
        }
    } else if (k == nv + nf + 1 && in.a && !views.empty()) {
        std::string name;
        if (Platform::AskText("The new folder's name", "", name)) {
            views[view].folders.push_back({name, {}});
            BuildView();
            Notice(!styles.empty() && CurStyle().folders ? "A game's or program's options (Options on the shelf) put it in the folder"
                                                          : "This style shows no folders: a grid one does (Channels, Glass, Pastel, Grid, Cards)");
        }
    }
}

void App::DrawViews(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 30, h = 598;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Views and folders", 26, kColText);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);
    std::vector<Row> rows;
    for (std::size_t k = 0; k < views.size(); ++k) {
        Row r;
        r.label = views[k].name;
        r.value = SourceName(views[k].source);
        r.arrows = true;
        r.check = static_cast<int>(k) == view;
        r.help = "A shows it. Left and right: what it shows. Y: it keeps its own style (the one in use now), or not. X deletes it." +
                 std::string{views[k].style.empty() ? "" : " Its style: " + views[k].style + "."} +
                 (views[k].source == "picks" ? " Its options (the Options button, on a game or program on the shelf) put it in this view." : "");
        rows.push_back(std::move(r));
    }
    rows.push_back({"New view", "A", "A view of the games and programs you pick (with their options: Views and folders)."});
    if (!views.empty()) {
        for (const ViewDef::Folder& fo : views[view].folders) {
            std::string color_name = fo.color.empty() ? kFolderColors[0].name : fo.color;
            for (const FolderColor& fc : kFolderColors) {
                if (FolderColorOf(fo.color) == fc.rgb) {
                    color_name = fc.name;
                }
            }
            Row fr{"Folder: " + fo.name, Count(fo.members.size(), "thing", "things") + ", " + color_name,
                   "A opens it. Left and right: its colour (without a picture of its own in " + std::string{kFolderIcons} +
                       "). X deletes it (what is in it goes back to the view's top). In " + views[view].name + ".",
                   true};
            rows.push_back(std::move(fr));
        }
        rows.push_back({"New folder in " + views[view].name, "A",
                        "Folders show in the grid styles made for them (Channels, Glass, Pastel, Grid, Cards: style.json's \"folders\"). "
                        "Its options (the Options button, on a game or program on the shelf) put it in one."});
    }
    constexpr int kVisible = 7;
    DrawRows(c, x + 28, y + 76, w - 56, rows, views_cursor, kVisible);
    if (views_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, y + 76 + kVisible * (kRowH + kRowGap) + 14, w - 68, rows[views_cursor].help);
    }
    DrawHints(c, {{"A", "Open"}, {"< >", "Shows"}, {"Y", "Own style"}, {"X", "Delete"}, {"B", "Back"}});
}

void App::OpenPlace() {
    if (!Selected() || Selected()->form == Game::Form::Group) {
        Notice("A folder is changed in Settings > Views and folders");
        return;
    }
    place_cursor = 0;
    mode = Mode::Place;
}

void App::UpdatePlace(const Input& in) {
    // rows: each view that shows picks, then each folder of the view in use
    std::vector<std::pair<int, int>> rows; // (view, folder or -1)
    for (std::size_t k = 0; k < views.size(); ++k) {
        if (views[k].source == "picks") {
            rows.push_back({static_cast<int>(k), -1});
        }
    }
    if (!views.empty()) {
        for (std::size_t f = 0; f < views[view].folders.size(); ++f) {
            rows.push_back({view, static_cast<int>(f)});
        }
    }
    if (in.b) {
        SaveViews();
        const std::string keep = Selected() ? Selected()->path : std::string{};
        mode = Mode::Shelf;
        BuildView(keep);
        return;
    }
    if (in.up && place_cursor > 0) {
        --place_cursor;
    }
    if (in.down && place_cursor < static_cast<int>(rows.size()) - 1) {
        ++place_cursor;
    }
    const Game* g = Selected();
    if (!g || rows.empty() || !(in.a || in.left || in.right)) {
        return;
    }
    const auto [vk, fk] = rows[place_cursor];
    std::vector<std::string>& list = fk < 0 ? views[vk].picks : views[vk].folders[fk].members;
    if (const auto it = std::find(list.begin(), list.end(), g->path); it != list.end()) {
        list.erase(it);
    } else {
        if (fk >= 0) {
            for (ViewDef::Folder& other : views[vk].folders) { // (in one folder of a view at a time)
                other.members.erase(std::remove(other.members.begin(), other.members.end(), g->path), other.members.end());
            }
        }
        list.push_back(g->path);
    }
}

void App::DrawPlace(Canvas& c) {
    const Game* g = Selected();
    if (!g) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 760, x = (W - w) / 2, y = 60, h = 540;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, font.Truncate(g->title, 26, w - 56), 26, kColText);
    font.Draw(c, x + 28, y + 70, "Its views and folders", 16, kColTextDim);
    std::vector<Row> rows;
    for (const ViewDef& v : views) {
        if (v.source == "picks") {
            const bool in = std::find(v.picks.begin(), v.picks.end(), g->path) != v.picks.end();
            rows.push_back({"View: " + v.name, in ? "In it" : "Not in it", "A puts it in this view, or takes it out.", true, in});
        }
    }
    if (!views.empty()) {
        for (const ViewDef::Folder& fo : views[view].folders) {
            const bool in = std::find(fo.members.begin(), fo.members.end(), g->path) != fo.members.end();
            rows.push_back({"Folder: " + fo.name, in ? "In it" : "Not in it",
                            "A puts it in this folder of " + views[view].name + " (out of any other of it), or takes it out.", true, in});
        }
    }
    if (rows.empty()) {
        font.Draw(c, x + 28, y + 130, "No view of your own nor folder yet: Settings > Views and folders makes them.", 17, kColTextDim);
    } else {
        DrawRows(c, x + 28, y + 96, w - 56, rows, place_cursor, 6);
        if (place_cursor < static_cast<int>(rows.size())) {
            DrawHelp(c, x + 34, y + 96 + 6 * (kRowH + kRowGap) + 14, w - 68, rows[place_cursor].help);
        }
    }
    DrawHints(c, {{"A", "In / out"}, {"B", "Back"}});
}

// ---------------------------------------------------------------------------------------------
// The pointer: a Joy-Con 2 slid on a table as a mouse

void App::AddButtonHit(float x0, float y0, float x1, float y1, const std::string& hint) {
    static const std::pair<const char*, const char*> kByHint[] = {{"A", "play"},       {"X", "flip"},    {"Y", "options"}, {"ZR", "start_settings"},
                                                                  {"L R", "shelf"},     {"-", "settings"}, {"ZL", "transfer"}, {"+", "exit"},
                                                                  {"V", "views"},       {"D", "dump"},          {"E", "extraction"}};
    if (hint.size() > 1 && hint[0] == '@') {  // (a button no pad button does the work of: its action itself)
        hits.push_back({x0, y0, x1, y1, -1, -1, hint.substr(1)});
        return;
    }
    for (const auto& [h, action] : kByHint) {
        if (hint == h) {
            hits.push_back({x0, y0, x1, y1, -1, -1, action});
        }
    }
}

Request App::DoAction(const std::string& action) {
    focus_buttons = false;
    // actions with what they act on after a colon: a game, a program, a style, a view, a folder
    if (const std::size_t colon = action.find(':'); colon != std::string::npos) {
        const std::string kind = action.substr(0, colon), what = action.substr(colon + 1);
        const auto find = [&](std::vector<Game>& list) -> Game* {
            // (by its title id, its path on the card, or its name, in that order)
            for (Game& g : list) {
                if (!g.id.empty() && LowerCase(g.id) == LowerCase(what)) {
                    return &g;
                }
            }
            for (Game& g : list) {
                if (g.path == what) {
                    return &g;
                }
            }
            for (Game& g : list) {
                if (LowerCase(g.title) == LowerCase(what)) {
                    return &g;
                }
            }
            return nullptr;
        };
        if (kind == "game" || kind == "select") {
            for (std::size_t k = 0; k < games.size(); ++k) {
                if (&games[k] == find(games)) {
                    selected = static_cast<int>(k);
                    position = static_cast<float>(selected);
                    lap = 0;
                    if (Arranged()) {
                        for (std::size_t s2 = 0; s2 < slots.size(); ++s2) {
                            if (slots[s2] == selected) {
                                slot_sel = static_cast<int>(s2);
                            }
                        }
                    }
                    break;
                }
            }
            if (kind == "select") {
                return {};
            }
            if (Game* g = find(library)) {
                return StartGame(*g);
            }
            Notice("No game \"" + what + "\" here", true);
        } else if (kind == "homebrew") {
            if (Exists(what)) {
                return {Request::Kind::Homebrew, what, {}};
            }
            Notice("No program at " + what, true);
        } else if (kind == "style") {
            for (std::size_t k = 0; k < styles.size(); ++k) {
                if (styles[k].id == what || LowerCase(styles[k].name) == LowerCase(what)) {
                    UseStyle(static_cast<int>(k));
                    return {};
                }
            }
            Notice("No style \"" + what + "\"", true);
        } else if (kind == "view") {
            for (std::size_t k = 0; k < views.size(); ++k) {
                if (LowerCase(views[k].name) == LowerCase(what)) {
                    StepView(static_cast<int>(k) - view);
                    return {};
                }
            }
            Notice("No view \"" + what + "\"", true);
        } else if (kind == "folder") {
            if (!views.empty()) {
                for (const ViewDef::Folder& fo : views[view].folders) {
                    if (LowerCase(fo.name) == LowerCase(what)) {
                        open_group = fo.name;
                        BuildView();
                        return {};
                    }
                }
            }
            Notice("No folder \"" + what + "\" in this view", true);
        } else if (kind == "notice") {
            Notice(StyleWords(what));
        } else if (kind == "sound") {
            Sound::Effect(what);
        }
        return {};
    }
    if (action == "random" || action == "first" || action == "last" || action == "back" || action == "home") {
        const int n = static_cast<int>(games.size());
        if (action == "back" || action == "home") {
            // (out of the folder; home: and the first game)
            if (!open_group.empty()) {
                const std::string was = "folder:" + open_group;
                open_group.clear();
                BuildView(action == "back" ? was : std::string{});
            }
            if (action == "back") {
                return {};
            }
        }
        if (n > 0) {
            selected = action == "random" ? static_cast<int>(std::rand() % n) : action == "last" ? n - 1 : 0;
            position = static_cast<float>(selected);
            lap = 0;
            flipped = false;
            for (std::size_t s2 = 0; s2 < slots.size(); ++s2) {
                if (slots[s2] == selected) {
                    slot_sel = static_cast<int>(s2);
                }
            }
        }
        return {};
    }
    Game* game = Selected();
    if (action == "play") {
        return game ? StartGame(*game) : Request{};
    }
    if (action == "flip") {
        flipped = !flipped;
    } else if (action == "options") {
        if (game && game->IsGame()) {
            OpenSheet();
        } else if (game) {
            OpenPlace(); // (a homebrew program or a folder: its views and folders)
        }
    } else if (action == "start_settings") {
        // the screen before a start through LayeredFS, also when it was set not to be shown again
        if (!game || !game->IsGame()) {
            Notice("Only a game has start settings");
        } else if (!lfs.usable || !StartsLayered(*game)) {
            Notice(lfs.usable ? "This game starts with the game loader: its start settings are in its options"
                              : "This kaiHEN has no LayeredFS: " + lfs.why,
                   !lfs.usable);
        } else {
            OpenPrestart();
        }
    } else if (action == "page_prev" || action == "page_next" || action == "prev" || action == "next") {
        // (a page of a grid back or on; one game in a line)
        const int sign = action == "page_prev" || action == "prev" ? -1 : 1;
        if (action == "prev" || action == "next") {
            Jump(sign);
        } else if (Arranged()) {
            Jump(sign);
        } else {
            Input step;
            step.zl = sign < 0;
            step.zr = sign > 0;
            UpdateShelf(step);
        }
    } else if (action == "shelf" || action == "style") {
        StepStyle(1);
        Notice(std::string{"Style: "} + CurStyle().name);
    } else if (action == "settings") {
        mode = Mode::Settings;
        settings_cursor = 0;
    } else if (action == "transfer") {
        OpenTransfer();
    } else if (action == "exit") {
        PutQuestion(Ask::Exit, "Close nx2-flow?", "Back to the homebrew menu.", "Close", "Back");
    } else if (action == "extraction") {
        OpenFiles();
    } else if (action == "source") {
        SetSource((Source() + 1) % 3);
    } else if (action == "views") {
        StepView(1);
    } else if (action == "dump") {
        OpenDump();
    }
    return {};
}

Request App::UpdatePointer(const Input& in) {
    const int count = static_cast<int>(games.size());
    // what is under it: the last drawn on top
    const Hit* under = nullptr;
    for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
        if (pointer_x >= it->x0 && pointer_x <= it->x1 && pointer_y >= it->y0 && pointer_y <= it->y1) {
            under = &*it;
            break;
        }
    }
    const std::string nav = styles.empty() ? std::string{"line"} : CurStyle().navigation;
    const bool hover_selects = Arranged() || nav == "grid" || nav == "vertical";
    const auto select = [&](const Hit& h) { SelectHit(h); };
    if (under && hover_selects && under->action.empty()) {
        select(*under);
    }
    if (in.wheel) {
        Input step;
        if (nav == "vertical" || nav == "grid") {
            step.up = in.wheel > 0, step.down = in.wheel < 0;
        } else {
            step.left = in.wheel > 0, step.right = in.wheel < 0;
        }
        const bool was = pointer_on;
        pointer_on = false;
        UpdateShelf(step);
        pointer_on = was;
        return {};
    }
    if (in.right_click) {
        if (carry >= 0) {
            carry = -1;
        } else if (!open_group.empty()) {
            Input back;
            back.b = true;
            pointer_on = false;
            UpdateShelf(back);
            pointer_on = true;
        }
        return {};
    }
    if (!in.click || !under) {
        return {};
    }
    Pressed(under->x0, under->y0, under->x1, under->y1);
    if (!under->action.empty()) {
        return DoAction(under->action);
    }
    if (Arranged()) {
        // a click: a game started, or (moving one) put down in the place clicked
        if (carry >= 0) {
            std::swap(slots[carry], slots[slot_sel]);
            carry = -1;
            selected = slots[slot_sel] >= 0 ? slots[slot_sel] : selected;
            SaveArrangement();
            return {};
        }
        return slots[slot_sel] >= 0 ? StartGame(games[slots[slot_sel]]) : Request{};
    }
    const int chosen = selected + lap * count;
    if (under->place == chosen || hover_selects) {
        return StartGame(games[selected]); // (the one in front: started)
    }
    select(*under); // (one at a side: brought to the front)
    return {};
}

void App::DrawCursor(Canvas& c) {
    if (!pointer_on) {
        return;
    }
    Style* look = styles.empty() ? nullptr : &CurStyle();
    const float x = static_cast<float>(pointer_x), y = static_cast<float>(pointer_y);
    const Image* img = look ? StyleCursor(*look) : nullptr;
    const int size = look ? look->cursor_size : 48;
    if (img) {
        const float s = static_cast<float>(size) / std::max(img->w, img->h);
        const float x0 = x - look->cursor_hot_x * s, y0 = y - look->cursor_hot_y * s;
        if (GpuSink* gpu = GpuFor(c)) {
            (void)gpu; // (over everything: drawn on the canvas, which the GPU lays over its own drawing)
        }
        for (int yy = 0; yy < static_cast<int>(img->h * s); ++yy) {
            for (int xx = 0; xx < static_cast<int>(img->w * s); ++xx) {
                const u32 p = img->px[static_cast<std::size_t>(std::min(img->h - 1, static_cast<int>(yy / s))) * img->w +
                                      std::min(img->w - 1, static_cast<int>(xx / s))];
                c.Blend(static_cast<int>(x0) + xx, static_cast<int>(y0) + yy, p | 0xFF000000u, static_cast<u8>(p >> 24));
            }
        }
    } else if (look && look->cursor_shape == "hand") {
        // a pointing hand, drawn: a finger up from a rounded palm, an outline round it
        const float u = size / 64.0f;
        const auto box = [&](float bx, float by, float bw, float bh, float r, u32 col) {
            c.FillRoundRect(static_cast<int>(x + bx * u), static_cast<int>(y + by * u), static_cast<int>(bw * u), static_cast<int>(bh * u),
                            static_cast<int>(r * u), col);
        };
        const u32 edge = MakeColor(70, 70, 80), skin = MakeColor(255, 255, 255);
        box(-8, -2, 16, 34, 8, edge);   // the finger's outline
        box(-11, 22, 38, 34, 12, edge); // the palm's
        box(-5, 1, 10, 30, 5, skin);
        box(-8, 25, 32, 28, 10, skin);
        for (int k = 0; k < 3; ++k) { // the folded fingers' creases
            c.FillRect(static_cast<int>(x + (6 + k * 7) * u), static_cast<int>(y + 27 * u), static_cast<int>(1.5f * u + 1),
                       static_cast<int>(9 * u), MakeColor(190, 190, 200));
        }
    } else {
        // the menu's own arrow
        const float u = size / 48.0f;
        for (int row = 0; row < static_cast<int>(34 * u); ++row) {
            const int w = std::min(row, static_cast<int>(22 * u)) * 2 / 3 + 1;
            const bool tail = row > static_cast<int>(22 * u);
            c.FillRect(static_cast<int>(x) - 1, static_cast<int>(y) + row, tail ? 0 : w + 2, 1, MakeColor(30, 30, 36));
            if (!tail) {
                c.FillRect(static_cast<int>(x), static_cast<int>(y) + row, std::max(0, w - 1), 1, MakeColor(255, 255, 255));
            }
        }
        c.FillRect(static_cast<int>(x + 6 * u), static_cast<int>(y + 18 * u), static_cast<int>(5 * u), static_cast<int>(16 * u),
                   MakeColor(30, 30, 36));
        c.FillRect(static_cast<int>(x + 7 * u), static_cast<int>(y + 18 * u), static_cast<int>(3 * u), static_cast<int>(15 * u),
                   MakeColor(255, 255, 255));
    }
    if (look && look->cursor_player) {
        // the player's number, on a badge by the hand
        const std::string& p = look->cursor_player_text;
        const int tw = font.Measure(p, 15) + 12;
        const int bx = static_cast<int>(x + size * 0.38f), by = static_cast<int>(y + size * 0.62f);
        c.FillRoundRect(bx, by, tw, 22, 11, look->cursor_player_color);
        font.Draw(c, bx + 6, by + 16, p, 15, MakeColor(255, 255, 255));
    }
}

// ---------------------------------------------------------------------------------------------
// A style's own words, filled in

std::string App::StyleWords(const std::string& text) const {
    if (text.find('{') == std::string::npos) {
        return text;
    }
    std::string out;
    const std::time_t now = std::time(nullptr);
    const std::tm* tm = std::localtime(&now);
    for (std::size_t k = 0; k < text.size();) {
        const std::size_t open = text.find('{', k);
        if (open == std::string::npos) {
            out += text.substr(k);
            break;
        }
        out += text.substr(k, open - k);
        const std::size_t close = text.find('}', open);
        if (close == std::string::npos) {
            out += text.substr(open);
            break;
        }
        const std::string key = text.substr(open + 1, close - open - 1);
        char buf[32] = "";
        if (key == "time" && tm) {
            std::strftime(buf, sizeof buf, "%H:%M", tm);
            out += buf;
        } else if (key == "date" && tm) {
            std::strftime(buf, sizeof buf, "%d/%m/%Y", tm);
            out += buf;
        } else if ((key == "weekday" || key == "day" || key == "month" || key == "monthname" || key == "year" || key == "time12" ||
                    key == "ampm" || key == "shortdate") && tm) {
            const char* f = key == "weekday" ? "%a" : key == "day" ? "%d" : key == "month" ? "%m" : key == "monthname" ? "%b"
                            : key == "year" ? "%Y" : key == "time12" ? "%I:%M" : key == "ampm" ? "%p" : "%d/%m";
            std::strftime(buf, sizeof buf, f, tm);
            out += key == "time12" && buf[0] == '0' ? buf + 1 : buf;
        } else if (key == "battery") {
            const int pct = Platform::Battery();
            out += pct >= 0 ? std::to_string(pct) + "%" : std::string{};
        } else if (key == "count") {
            out += std::to_string(games.size());
        } else if (key == "index") {
            out += std::to_string(selected + 1);
        } else if (key == "style" && !styles.empty()) {
            out += styles[style].name;
        } else if (key == "source") {
            out += source_pc ? "PC" : source_usb ? "USB" : "SD";
        } else if (!games.empty() && selected < static_cast<int>(games.size())) {
            out += GameFact(games[selected], key); // (title, publisher, version, size, kind, id, slot, start, line)
        }
        k = close + 1;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// What a style's label can say of a game

std::string App::GameFact(const Game& game, const std::string& field) const {
    if (field == "title") {
        return game.title;
    }
    if (field == "publisher") {
        return game.publisher;
    }
    if (field == "version") {
        return game.version.empty() ? std::string{} : "Version " + game.version;
    }
    if (field == "size") {
        return game.size ? HumanSize(game.size) : std::string{};
    }
    if (field == "kind" && game.form == Game::Form::Homebrew) {
        return "Homebrew";
    }
    if (field == "kind" && game.form == Game::Form::Group) {
        return "Folder: " + game.note;
    }
    if (field == "slot" && !game.IsGame()) {
        return {};
    }
    if (field == "start" && !game.IsGame()) {
        return {};
    }
    if (field == "kind") {
        const bool card = game.card_dump;
        return game.form == Game::Form::Folder ? "Game folder (LayeredFS)"
               : game.form == Game::Form::Nsp  ? (card ? "Game card dump" : "NSP file")
                                               : "NUP file";
    }
    if (field == "id") {
        return game.id.empty() ? std::string{} : "Title " + game.id;
    }
    if (field == "slot") {
        return "Saved data: " + (game.slot.empty() ? std::string{"default"} : game.slot);
    }
    if (field == "start") {
        return StartsLayered(game) ? "Starts through LayeredFS" : "Starts with the game loader";
    }
    if (field == "line") {
        // (publisher, version and size on one line)
        std::string out = game.publisher;
        if (!game.version.empty()) {
            out += (out.empty() ? "" : "   |   ") + std::string{"v"} + game.version;
        }
        if (game.size) {
            out += (out.empty() ? "" : "   |   ") + HumanSize(game.size);
        }
        return out;
    }
    if (field == "note") {
        return game.note;
    }
    if (field == "error") {
        return game.error.empty() ? std::string{} : "Can't be started: " + game.error;
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// An arranged style: its pages of places

bool App::Arranged() const {
    return !styles.empty() && styles[style].arrange && !games.empty();
}

void App::MakeSlots() {
    const Style& st = CurStyle();
    const int pp = st.arrange_columns * st.arrange_rows;
    const int count = static_cast<int>(games.size());
    std::vector<int> placed(static_cast<std::size_t>(count), -1);
    std::vector<std::pair<int, int>> wanted; // (place, game)
    // /nx2-flow/arrange/<style>.txt: a line a game, "<place>\t<its path>"
    if (std::FILE* f = std::fopen(OnCard("/nx2-flow/arrange/" + st.id + "@" + ViewKey() + ".txt").c_str(), "rb")) {
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            char* tab = std::strchr(line, '\t');
            if (!tab) {
                continue;
            }
            *tab = 0;
            std::string path = tab + 1;
            while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) {
                path.pop_back();
            }
            const int place = std::atoi(line);
            for (int g = 0; g < count; ++g) {
                if (games[g].path == path && placed[g] < 0 && place >= 0 && place < 4096) {
                    placed[g] = place;
                    wanted.push_back({place, g});
                }
            }
        }
        std::fclose(f);
    }
    int last = -1;
    for (const auto& [place, g] : wanted) {
        last = std::max(last, place);
    }
    const int pages = std::max((last + pp) / pp, (count + pp - 1) / pp) + 1; // (and an empty page at the end)
    slots.assign(static_cast<std::size_t>(pages * pp), -1);
    for (const auto& [place, g] : wanted) {
        if (slots[place] < 0) {
            slots[place] = g;
        } else {
            placed[g] = -1;
        }
    }
    // (the games no line places: in the first empty places, in the library's order)
    int free_at = 0;
    for (int g = 0; g < count; ++g) {
        if (placed[g] >= 0) {
            continue;
        }
        while (free_at < static_cast<int>(slots.size()) && slots[free_at] >= 0) {
            ++free_at;
        }
        if (free_at >= static_cast<int>(slots.size())) {
            slots.resize(slots.size() + pp, -1);
        }
        slots[free_at] = g;
    }
    slots_for = st.id + "|" + ViewKey() + "|" + std::to_string(count);
    slot_sel = 0;
    for (std::size_t k = 0; k < slots.size(); ++k) {
        if (slots[k] == selected) {
            slot_sel = static_cast<int>(k);
        }
    }
    page_pos = static_cast<float>(slot_sel / pp);
    carry = -1;
}

void App::SaveArrangement() {
    MakeFolders("/nx2-flow/arrange");
    if (std::FILE* f = std::fopen(OnCard("/nx2-flow/arrange/" + CurStyle().id + "@" + ViewKey() + ".txt").c_str(), "wb")) {
        for (std::size_t k = 0; k < slots.size(); ++k) {
            if (slots[k] >= 0) {
                std::fprintf(f, "%d\t%s\n", static_cast<int>(k), games[slots[k]].path.c_str());
            }
        }
        std::fclose(f);
    }
}

Request App::UpdateArranged(const Input& in) {
    const Style& st = CurStyle();
    if (slots_for != st.id + "|" + ViewKey() + "|" + std::to_string(games.size())) {
        MakeSlots();
    }
    const int cols = st.arrange_columns, rows = st.arrange_rows, pp = cols * rows;
    const int pages = static_cast<int>(slots.size()) / pp;
    int page = slot_sel / pp, r = (slot_sel % pp) / cols, col = (slot_sel % pp) % cols;
    if (in.left) {
        if (col > 0) {
            --col;
        } else if (page > 0) {
            --page, col = cols - 1;
        }
    }
    if (in.right) {
        if (col < cols - 1) {
            ++col;
        } else if (page < pages - 1) {
            ++page, col = 0;
        }
    }
    if (in.up && r > 0) {
        --r;
    }
    if (in.down && r < rows - 1) {
        ++r;
    }
    slot_sel = page * pp + r * cols + col;
    if (carry < 0 && slots[slot_sel] >= 0 && slots[slot_sel] != selected) {
        selected = slots[slot_sel];
        position = static_cast<float>(selected);
        flipped = false;
    }
    if (carry >= 0) {
        // moving a game: A puts it in the selected place (the game there goes to where it came from), B leaves it
        const int target = slots[slot_sel];
        if (in.a && target >= 0 && slot_sel != carry && target < static_cast<int>(games.size()) &&
            games[target].form == Game::Form::Group && slots[carry] >= 0 && games[slots[carry]].form != Game::Form::Group) {
            // (a game let go on a folder: in it)
            const std::string folder = games[target].title;
            const std::string path = games[slots[carry]].path;
            carry = -1;
            a_armed = false;
            for (ViewDef::Folder& fo : views[view].folders) {
                fo.members.erase(std::remove(fo.members.begin(), fo.members.end(), path), fo.members.end()); // (in one folder only)
                if (fo.name == folder) {
                    fo.members.push_back(path);
                }
            }
            SaveViews();
            BuildView(games[target].path);
            slots_for.clear();
            Notice("In the folder " + folder);
            return {};
        }
        if (in.a) {
            std::swap(slots[carry], slots[slot_sel]);
            carry = -1;
            a_armed = false;
            selected = slots[slot_sel];
            SaveArrangement();
            // (a game moved onto the last page: another empty one after it)
            if (slot_sel / pp == pages - 1) {
                slots.resize(slots.size() + pp, -1);
            }
        } else if (in.b) {
            carry = -1;
        }
        return {};
    }
    const bool on_game = slots[slot_sel] >= 0;
    if (in.zl || in.zr) {
        Jump(in.zr ? 1 : -1); // (a page, either way)
        return {};
    }
    if (in.a && !on_game && st.folders && open_group.empty() && !views.empty()) {
        // (A on an empty place: a new folder there, named now)
        std::string name;
        if (Platform::AskText("The new folder's name", "", name) && !name.empty()) {
            for (const ViewDef::Folder& fo : views[view].folders) {
                if (fo.name == name) {
                    Notice("There is a folder of that name already", true);
                    return {};
                }
            }
            SaveArrangement(); // (the games where they are now: the folder takes an empty place, nothing else moves)
            views[view].folders.push_back({name, {}});
            SaveViews();
            const int place = slot_sel;
            BuildView("folder:" + name);
            MakeSlots();
            // (the new folder in the place chosen: it was put in the first empty one)
            for (std::size_t k = 0; k < slots.size(); ++k) {
                if (slots[k] >= 0 && games[slots[k]].path == "folder:" + name && place < static_cast<int>(slots.size())) {
                    std::swap(slots[k], slots[place]);
                    slot_sel = place;
                    selected = slots[place];
                }
            }
            SaveArrangement();
            Notice("Folder made: hold A on a game, then let it go on the folder to put it in. Its picture: " +
                   std::string{kFolderIcons} + "/" + FolderIconName(name) + ".png or .jpg");
        }
        return {};
    }
    // A: let go soon, the game starts; held half a second, it is picked up to be moved
    if (in.a && on_game) {
        a_armed = true;
        a_hold = 0.0f;
    }
    if (a_armed) {
        if (in.hold_a) {
            a_hold += last_dt;
            if (a_hold >= 0.5f) {
                a_armed = false;
                carry = slot_sel;
                Notice("Choose a place for it, then A. B leaves it where it was");
            }
        } else {
            a_armed = false;
            if (on_game) {
                return StartGame(games[slots[slot_sel]]);
            }
        }
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// Styles (style.h)

void App::LoadAllStyles() {
    styles = LoadStyles();
    style = 0;
    const std::string wanted = LowerCase(style_wanted);
    for (std::size_t k = 0; k < styles.size(); ++k) {
        if (styles[k].problem.empty() && (styles[k].id == style_wanted || LowerCase(styles[k].name) == wanted)) {
            style = static_cast<int>(k);
        }
    }
    script.Unload();
}

void App::UseStyle(int index) {
    if (index < 0 || index >= static_cast<int>(styles.size()) || index == style) {
        return;
    }
    style = index;
    script.Unload();
    slots_for.clear(); // (an arranged style's places: made again for it)
    carry = -1;
    if (!library.empty()) {
        // (a style that shows folders, or one that doesn't: the view made again)
        const std::string keep = Selected() ? Selected()->path : std::string{};
        BuildView(keep);
    }
    ApplyLook();
    if (!ShelfLoops()) {
        lap = 0;
        position = static_cast<float>(selected);
    }
    settings_changed = true;
}

void App::StepStyle(int dir) {
    const int n = static_cast<int>(styles.size());
    for (int step = 1; step <= n; ++step) {
        const int k = ((style + dir * step) % n + n) % n;
        if (styles[k].problem.empty() && styles_off.count(styles[k].id) == 0) {
            UseStyle(k);
            return;
        }
    }
}

// The style's sounds and music, at the menu's levels.
void App::ApplySound() {
    static const float kLevel[] = {0.0f, 0.3f, 0.6f, 1.0f};
    Sound::Levels(kLevel[std::clamp(sound_level, 0, 3)], kLevel[std::clamp(music_level, 0, 3)]);
    if (styles.empty()) {
        return;
    }
    const Style& st = CurStyle();
    const std::string base = st.folder.empty() ? std::string{} : st.folder + "/";
    std::map<std::string, std::string> files;
    if (!base.empty()) {
        for (const auto& [name, file] : st.sounds) {
            files[name] = OnCard(base + file);
        }
    }
    Sound::UseEffects(files, st.sounds_volume);
    std::string music = !base.empty() && !st.music.empty() ? OnCard(base + st.music) : std::string{};
    if (!st.music_per_game.empty()) {
        // (the selected game's own, when its folder has one: <title id>.wav, else <its name>.wav)
        if (const Game* g = Selected()) {
            for (const std::string& name : {g->id, g->title}) {
                if (!name.empty() && Exists(st.music_per_game + "/" + name + ".wav")) {
                    music = OnCard(st.music_per_game + "/" + name + ".wav");
                    break;
                }
            }
        }
        music_for = Selected() ? Selected()->path : std::string{};
    }
    Sound::Music(music_level > 0 ? music : std::string{}, st.music_volume, st.music_loop);
    if (const std::string problems = Sound::Problems(); !problems.empty()) {
        if (std::FILE* f = std::fopen(OnCard("/nx2-flow/style-log.txt").c_str(), "a")) {
            std::fprintf(f, "%s: %s", st.id.c_str(), problems.c_str());
            std::fclose(f);
        }
    }
}

// The pad's button that does an action on the shelf (its label), or nothing.
std::string App::KeyFor(const std::string& action) {
    if (action == "play") {
        return "A";
    }
    if (action == "shelf" || action == "style") {
        return "L R";
    }
    if (action == "views") {
        return "LS";
    }
    if (!styles.empty()) {
        if (action == CurStyle().key_x) {
            return "X";
        }
        if (action == CurStyle().key_y) {
            return "Y";
        }
    }
    return {};
}

bool App::Labels() {
    return show_labels && (styles.empty() || CurStyle().labels);
}

void App::DrawProgress(Canvas& c, const std::string& title, const std::string& line, int files, float seconds) {
    const int W = c.Width(), H = c.Height();
    FillGradientV(c, 0, 0, W, H, kColBg, kColBg);
    font.Draw(c, 48, 62, "nx2-flow", 26, kColText);
    font.Draw(c, 48 + font.Measure("nx2-flow", 26) + 16, 62, "Getting it ready: a few seconds", 18, kColTextDim);
    c.FillRect(48, 84, W - 96, 1, kColLine);
    // (the work at hand, a turning mark beside it)
    const int y = 150;
    c.FillRoundRect(48, y, W - 96, 64, 14, kColSurface);
    c.FillRect(48, y + 12, 6, 40, kColAccent);
    for (int k = 0; k < 8; ++k) {
        const float a = seconds * 6.0f + k * 0.785398f;
        const u8 alpha = static_cast<u8>(40 + 215 * k / 7);
        FillDisc(c, 96 + std::cos(a) * 14.0f, y + 32 + std::sin(a) * 14.0f, 3.2f, WithAlpha(kColAccent, alpha));
    }
    font.Draw(c, 132, y + 40, font.Truncate(title, 22, W - 220), 22, kColText);
    // (what it said last, and how many files so far)
    const int by = y + 92;
    c.FillRoundRect(48, by, W - 96, H - by - 96, 14, kColHintBar);
    int ty = by + 40;
    if (files > 0) {
        font.Draw(c, 72, ty, std::to_string(files) + (files == 1 ? " file so far" : " files so far"), 18, kColAccent);
        ty += 34;
    }
    for (const std::string& l : WrapLines(font, line, 17, W - 144)) {
        if (ty > H - 120) {
            break;
        }
        font.Draw(c, 72, ty, l, 17, kColTextDim);
        ty += 26;
    }
    const std::string foot = "Working: this goes on by itself";
    font.Draw(c, (W - font.Measure(foot, 16)) / 2, H - 44, foot, 16, kColTextDim);
}

void App::Pressed(float x0, float y0, float x1, float y1) {
    press_x0 = x0, press_y0 = y0, press_x1 = x1, press_y1 = y1;
    press_at = time;
    press_sounded = true;
    Sound::Effect("select");
}

// The ring round what was just pressed: bright at once, then widening and fading over a quarter of a second.
void App::DrawPressed(Canvas& c) {
    const float t = (time - press_at) / 0.28f;
    if (t < 0.0f || t >= 1.0f) {
        return;
    }
    const float grow = 3.0f + 8.0f * t, w = 4.0f;
    const u8 a = static_cast<u8>(230.0f * (1.0f - t));
    const u32 color = WithAlpha(kColAccent, a);
    const float x0 = press_x0 - grow, y0 = press_y0 - grow, x1 = press_x1 + grow, y1 = press_y1 + grow;
    const float r = std::min(18.0f, std::min(x1 - x0, y1 - y0) / 2);
    FillRoundRectShaded(c, x0, y0, x1 - x0, w, 2.0f, color, color);
    FillRoundRectShaded(c, x0, y1 - w, x1 - x0, w, 2.0f, color, color);
    FillRoundRectShaded(c, x0, y0 + r * 0.3f, w, y1 - y0 - r * 0.6f, 2.0f, color, color);
    FillRoundRectShaded(c, x1 - w, y0 + r * 0.3f, w, y1 - y0 - r * 0.6f, 2.0f, color, color);
    // (and a soft fill over it, the first moment)
    if (t < 0.5f) {
        const u32 fill = WithAlpha(kColAccent, static_cast<u8>(70.0f * (1.0f - 2.0f * t)));
        FillRoundRectShaded(c, press_x0, press_y0, press_x1 - press_x0, press_y1 - press_y0, r, fill, fill);
    }
}

App::SoundState App::SoundNow() const {
    SoundState s;
    s.mode = static_cast<int>(mode);
    s.ask = static_cast<int>(ask);
    s.style = style;
    s.view = view;
    s.carry = carry;
    s.selected = selected;
    s.slot = slot_sel;
    s.page = Arranged() ? slot_sel / std::max(1, styles[style].arrange_columns * styles[style].arrange_rows) : 0;
    s.group = open_group;
    s.focus = focus_action + "@" + std::to_string(static_cast<int>(focus_cx)) + "," + std::to_string(static_cast<int>(focus_cy));
    s.focus_on = focus_buttons;
    s.cursors = styles_cursor + 7L * views_cursor + 31L * place_cursor + 131L * sheet_cursor + 521L * advanced_cursor + 2053L * saves_cursor +
                8209L * settings_cursor + 32771L * picker_cursor + 131101L * pick_cursor + 524309L * dup_cursor;
    return s;
}

// One effect for what an Update changed (the first that fits).
void App::SoundsFor(const SoundState& b, const Input& in) {
    const SoundState n = SoundNow();
    const char* effect = nullptr;
    if (press_sounded) {
        press_sounded = false; // (a press made its own already)
        if (n.ask == b.ask && n.mode == b.mode) {
            return;
        }
    }
    if (n.ask != b.ask && n.ask != static_cast<int>(Ask::None)) {
        effect = ask_warning ? "error" : "ask";
    } else if (n.mode != b.mode) {
        effect = n.mode == static_cast<int>(Mode::Shelf) ? "back" : "open";
    } else if (n.ask != b.ask) {
        effect = in.b ? "close" : "select";
    } else if (n.style != b.style) {
        effect = "style";
    } else if (n.view != b.view || n.group != b.group) {
        effect = "page";
    } else if (n.carry != b.carry) {
        effect = n.carry >= 0 ? "carry" : "drop";
    } else if (n.page != b.page) {
        effect = "page";
    } else if (n.selected != b.selected || n.slot != b.slot || n.cursors != b.cursors) {
        effect = "move";
    } else if (n.focus_on != b.focus_on || (n.focus_on && n.focus != b.focus)) {
        effect = "focus";
    } else if (n.mode != static_cast<int>(Mode::Shelf) && (in.left || in.right)) {
        effect = "toggle";
    } else if (in.a || in.click) {
        effect = "select";
    } else if (in.b) {
        effect = "back";
    }
    if (effect) {
        Sound::Effect(effect);
    }
}

void App::ApplyLook() {
    ApplySound();
    if (styles.empty()) {
        ApplyTheme(light);
        g_shelf_cases = cases;
        return;
    }
    const Style& st = CurStyle();
    ApplyTheme(st.theme == "dark" ? false : st.theme == "light" ? true : light);
    ApplyStyleColors(st);
    g_shelf_cases = cases && st.cases;
    g_shelf_reflections = st.reflection;
    g_shelf_floating = st.floating;
    g_pixelate = st.pixelate;
    made.clear(); // (the covers made here take the theme's colours)
}

ShelfStyle App::NativeStyle() const {
    if (styles.empty()) {
        return ShelfStyle::Showroom;
    }
    const std::string& native = styles[style].native;
    for (int k = 0; k < static_cast<int>(ShelfStyle::Count); ++k) {
        if (!native.empty() && LowerCase(ShelfStyleName(static_cast<ShelfStyle>(k))) == native) {
            return static_cast<ShelfStyle>(k);
        }
    }
    return ShelfStyle::Count;
}

void App::StyleFailed(const std::string& error) {
    Style& bad = CurStyle();
    bad.problem = error;
    if (std::FILE* f = std::fopen(OnCard("/nx2-flow/style-log.txt").c_str(), "a")) {
        std::fprintf(f, "%s (%s): %s\n", bad.name.c_str(), bad.id.c_str(), error.c_str());
        std::fclose(f);
    }
    Notice("The style " + bad.name + " failed: " + error + " (/nx2-flow/style-log.txt)", true);
    // (back to the last one that ran, else the first that has no problem)
    int back = style_good >= 0 && style_good != style && styles[style_good].problem.empty() ? style_good : -1;
    for (int k = 0; back < 0 && k < static_cast<int>(styles.size()); ++k) {
        if (styles[k].problem.empty()) {
            back = k;
        }
    }
    if (back >= 0) {
        UseStyle(back);
    }
}

bool App::DrawStyleShelf(Canvas& c, const ShelfView& shelf, const std::function<ShelfItem(int)>& get) {
    if (styles.empty()) {
        return false;
    }
    Style& st = CurStyle();
    std::string error;
    if (script.Loaded() != st.id && !script.Load(st, error)) {
        StyleFailed(error);
        return false;
    }
    LayoutInput in;
    in.count = shelf.count;
    in.position = shelf.position;
    in.selected = shelf.chosen; // (the selected game's place: a grid rings it at once, while the rows slide to it)
    in.time = shelf.time;
    in.flip = shelf.flip;
    in.x = shelf.x, in.y = shelf.y, in.w = shelf.w, in.h = shelf.h;
    in.case_h = ShelfCaseHeight(shelf);
    in.floor = ShelfFloorY(shelf);
    in.loop = shelf.loop;
    in.gpu = gpu_now;
    in.columns = st.columns;
    std::vector<int> shown;
    if (Arranged() && !slots.empty()) {
        shown = slots;
        int carried = -1;
        if (carry >= 0 && carry < static_cast<int>(shown.size())) {
            carried = shown[carry];
            shown[carry] = -1; // (its place empty while it is carried)
        }
        in.slots = &shown;
        in.selected_slot = slot_sel;
        in.carrying = carried;
        in.page = page_pos;
        in.page_columns = st.arrange_columns;
        in.page_rows = st.arrange_rows;
    }
    std::vector<LayoutItem> before;
    before.swap(layout_items);
    if (!script.Layout(in, layout_items, error)) {
        if (error.find("interrupted") != std::string::npos && ++style_slow < 4 && !before.empty()) {
            layout_items.swap(before);
        } else {
            style_slow = 0;
            StyleFailed(error);
            return false;
        }
    } else {
        style_slow = 0;
    }
    style_good = style;
    std::vector<ShelfPlaced> placed;
    placed.reserve(layout_items.size());
    for (const LayoutItem& it : layout_items) {
        if (!it.empty && !shelf.loop && (it.place < 0 || it.place >= shelf.count)) {
            continue;
        }
        ShelfPlaced p;
        p.place = it.place;
        p.pose.cx = it.x, p.pose.cy = it.y, p.pose.h = it.h;
        p.pose.yaw = it.yaw, p.pose.pitch = it.pitch, p.pose.roll = it.roll;
        p.pose.shade = std::clamp(it.shade, 0.0f, 1.0f);
        p.pose.aspect = std::clamp(it.aspect, 0.05f, 40.0f);
        p.pose.depth = std::clamp(it.depth, 0.0f, 1.0f);
        p.pose.plain = it.plain || !g_shelf_cases;
        p.pose.crop = it.crop;
        p.reflect = it.reflect;
        p.z = it.z;
        p.icon = it.icon;
        p.gloss = it.gloss;
        p.outline = it.outline;
        p.outline_color = st.outline_color;
        p.pose.radius = std::clamp(it.radius, 0.0f, 0.5f);
        p.plate_pad = it.plate_pad, p.plate_pad_y = it.plate_pad_y, p.plate_radius = it.plate_radius;
        p.plate_top = it.plate_top, p.plate_bottom = it.plate_bottom;
        p.empty = it.empty;
        if (!it.model.empty()) {
            if (const auto m = st.models.find(it.model); m != st.models.end() && !m->second.tris.empty()) {
                p.model = &m->second;
            }
        }
        placed.push_back(p);
    }
    // (for the pointer: each game's face, and each empty place's, where it was drawn)
    for (const LayoutItem& it : layout_items) {
        const float w = it.h * std::clamp(it.aspect, 0.05f, 40.0f);
        if (it.empty && it.slot < 0) {
            continue;
        }
        hits.push_back({it.x - w / 2 - it.plate_pad, it.y - it.h / 2 - it.plate_pad_y, it.x + w / 2 + it.plate_pad,
                        it.y + it.h / 2 + it.plate_pad_y, it.empty ? -1 : it.place, it.slot, {}});
    }
    DrawShelfPlaced(c, font, shelf, std::move(placed), get);
    // (the titles a style writes beside its games)
    for (const LayoutItem& it : layout_items) {
        // (an empty item may carry a game's label too: a column of its facts beside it)
        if (!it.label || it.place < 0 || (!shelf.loop && it.place >= shelf.count) || shelf.count <= 0) {
            continue;
        }
        const Game& game = games[ShelfIndex(shelf, it.place)];
        const u8 a = static_cast<u8>(std::clamp(it.label_alpha, 0.0f, 1.0f) * 255.0f);
        const auto put = [&](const std::string& text, int size, u32 color0, float dy) {
            const u32 color = it.label_accent && color0 == kColText ? kColAccent : color0;
            const std::string shown = font.Truncate(text, size, static_cast<int>(it.label_width));
            const int tw = font.Measure(shown, size);
            const float x = it.x + it.label_dx - (it.label_align == "center" ? tw / 2.0f : it.label_align == "right" ? tw : 0.0f);
            font.Draw(c, static_cast<int>(x), static_cast<int>(it.y + it.label_dy + dy), shown, size, WithAlpha(color, a));
        };
        float dy = 0.0f;
        if (it.label_title) {
            put(game.title, it.label_size, kColText, 0.0f);
            dy = it.label_size * 1.25f;
        }
        if (it.label_sub && !game.publisher.empty()) {
            put(game.publisher + (game.version.empty() ? "" : "   v" + game.version), std::max(10, it.label_size * 3 / 4), kColTextDim, dy);
            dy += it.label_size;
        }
        for (const std::string& field : it.fields) {
            const std::string fact = GameFact(game, field);
            if (fact.empty()) {
                continue;
            }
            put(fact, it.line_size, field == "error" ? kColError : kColTextDim, dy + (dy > 0 ? 4.0f : 0.0f));
            dy += it.line_size * 1.45f;
        }
    }
    return true;
}

void App::OpenStyles() {
    styles_cursor = style;
    mode = Mode::Styles;
}

void App::UpdateStyles(const Input& in) {
    const int n = static_cast<int>(styles.size());
    if (in.b) {
        mode = Mode::Settings;
        return;
    }
    if (n == 0) {
        return;
    }
    if (in.up && styles_cursor > 0) {
        --styles_cursor;
    }
    if (in.down && styles_cursor < n - 1) {
        ++styles_cursor;
    }
    Style& st = styles[styles_cursor];
    if ((in.left || in.right) && st.problem.empty()) {
        // (in the cycle of L and R, or not: the one in use stays in it)
        if (styles_off.count(st.id)) {
            styles_off.erase(st.id);
        } else if (styles_cursor != style) {
            styles_off.insert(st.id);
        } else {
            Notice("The style in use stays in the cycle");
        }
        settings_changed = true;
    }
    if (in.a) {
        if (!st.problem.empty()) {
            Notice("It can't be used: " + st.problem, true);
        } else {
            styles_off.erase(st.id);
            UseStyle(styles_cursor);
        }
    }
    if (in.x) {
        std::string to, error;
        if (CopyStyle(st, to, error)) {
            Notice("Copied to " + to + "/: edit its style.json and layout.js there");
            const std::string keep = st.id;
            styles = LoadStyles();
            for (std::size_t k = 0; k < styles.size(); ++k) {
                if (styles[k].id == keep) {
                    style = static_cast<int>(k);
                }
            }
            script.Unload();
        } else {
            Notice(error, true);
        }
    }
    if (in.y) {
        // (the card's styles read again: one just copied there, or edited on a computer)
        const std::string keep = CurStyle().id;
        style_wanted = keep;
        LoadAllStyles();
        ApplyLook();
        styles_cursor = std::min(styles_cursor, static_cast<int>(styles.size()) - 1);
        Notice(Count(styles.size(), "style", "styles") + " found");
    }
}

void App::DrawStyles(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 30, h = 598;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Styles", 26, kColText);
    const std::string where = "Yours: /nx2-flow/styles/<name>/";
    font.Draw(c, x + w - 28 - font.Measure(where, 16), y + 44, where, 16, kColTextDim);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);
    std::vector<Row> rows;
    for (std::size_t k = 0; k < styles.size(); ++k) {
        const Style& st = styles[k];
        Row row;
        row.label = st.name + (st.builtin ? "" : "  (yours)");
        row.check = static_cast<int>(k) == style;
        row.arrows = st.problem.empty();
        row.value = !st.problem.empty() ? "can't be used" : styles_off.count(st.id) ? "Not in L / R" : "In L / R";
        row.help = !st.problem.empty() ? "It can't be used: " + st.problem
                                       : st.description + (st.author.empty() ? "" : "  By " + st.author + ".") +
                                             (st.builtin ? "  X copies it to /nx2-flow/styles/, to make your own from it." : "  " + st.folder + "/");
        rows.push_back(std::move(row));
    }
    constexpr int kVisible = 7;
    DrawRows(c, x + 28, y + 76, w - 56, rows, styles_cursor, kVisible);
    if (styles_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, y + 76 + kVisible * (kRowH + kRowGap) + 14, w - 68, rows[styles_cursor].help);
    }
    DrawHints(c, {{"A", "Use it"}, {"< >", "In L / R"}, {"X", "Copy"}, {"Y", "Read again"}, {"B", "Back"}});
}

const Image* App::MadeCover(Game& game) {
    if (const auto it = made.find(game.path); it != made.end()) {
        return &it->second;
    }
    constexpr int W = 320, H = 520; // (a case's own shape)
    Canvas canvas;
    canvas.Resize(W, H);
    // The case takes its colour from the icon: what the icon is, on the whole. With no icon,
    // from the name, so that two such games don't look alike.
    u32 sum[3] = {0x50, 0x58, 0x64};
    if (!game.icon.empty()) {
        u64 total[3] = {0, 0, 0};
        for (const u32 px : game.icon) {
            total[0] += px & 0xFF;
            total[1] += (px >> 8) & 0xFF;
            total[2] += (px >> 16) & 0xFF;
        }
        for (int k = 0; k < 3; ++k) {
            sum[k] = static_cast<u32>(total[k] / game.icon.size());
        }
    } else {
        u32 hash = 2166136261u;
        for (const char ch : game.title) {
            hash = (hash ^ static_cast<u8>(ch)) * 16777619u;
        }
        sum[0] = 0x40 + (hash & 0x7F);
        sum[1] = 0x40 + ((hash >> 8) & 0x7F);
        sum[2] = 0x40 + ((hash >> 16) & 0x7F);
    }
    const u32 base = MakeColor(static_cast<u8>(sum[0]), static_cast<u8>(sum[1]), static_cast<u8>(sum[2]));
    FillGradientV(canvas, 0, 0, W, H, MixColor(base, MakeColor(0, 0, 0), 0.30f), MixColor(base, MakeColor(0, 0, 0), 0.78f));
    constexpr int side = 256, top = 40;
    if (!game.icon.empty()) {
        canvas.BlitIcon(game.icon, game.icon_size, (W - side) / 2, top, side);
    } else {
        FillDisc(canvas, W / 2.0f, top + side / 2.0f, side * 0.42f, MixColor(base, MakeColor(255, 255, 255), 0.18f));
        const std::string initial = game.title.substr(0, game.title.empty() ? 0 : 1);
        font.Draw(canvas, (W - font.Measure(initial, 120)) / 2, top + side / 2 + 42, initial, 120, MakeColor(255, 255, 255));
    }
    std::vector<std::string> lines = WrapLines(font, game.title, 27, W - 40);
    if (lines.size() > 3) {
        lines.resize(3);
        lines.back() = font.Truncate(lines.back() + " ...", 27, W - 40);
    }
    int y = top + side + 54;
    for (const std::string& line : lines) {
        font.Draw(canvas, (W - font.Measure(line, 27)) / 2, y, line, 27, MakeColor(255, 255, 255));
        y += 34;
    }
    const std::string publisher = font.Truncate(game.publisher, 16, W - 40);
    font.Draw(canvas, (W - font.Measure(publisher, 16)) / 2, H - 26, publisher, 16, MakeColor(255, 255, 255, 0xB0));
    Image image;
    image.w = W;
    image.h = H;
    image.px.assign(canvas.Data(), canvas.Data() + static_cast<std::size_t>(W) * H);
    return &made.emplace(game.path, std::move(image)).first->second;
}

void App::DrawRows(Canvas& c, int x, int y, int w, const std::vector<Row>& rows, int cursor, int visible) {
    const int count = static_cast<int>(rows.size());
    if (visible <= 0 || visible > count) {
        visible = count;
    }
    const int first = std::clamp(cursor - visible / 2, 0, count - visible);
    for (int k = 0; k < visible; ++k) {
        const int index = first + k;
        const Row& row = rows[index];
        const int ry = y + k * (kRowH + kRowGap);
        const bool focused = index == cursor;
        if (row.primary) {
            // (the screen's action: a button in the accent colour, its label in the middle)
            if (focused) {
                DrawFocusRing(c, x, ry, w, kRowH, 10, time, kColAccent);
            } else {
                c.FillRoundRect(x, ry, w, kRowH, 10, kColAccent);
            }
            const std::string text = font.Truncate(row.label, 22, w - 44);
            font.Draw(c, x + (w - font.Measure(text, 22)) / 2, CenterBaseline(ry, kRowH, 22), text, 22, kColOnAccent);
            continue;
        }
        if (focused) {
            DrawFocusRing(c, x, ry, w, kRowH, 10, time, kColSurfaceHi);
        } else {
            c.FillRoundRect(x, ry, w, kRowH, 10, kColSurface);
        }
        int lx = x + 22;
        if (row.check) {
            DrawIcon(c, Icon::Check, lx + 9.0f, ry + kRowH / 2.0f, 20.0f, kColAccent);
            lx += 30;
        }
        const int value_w = font.Measure(row.value, 19);
        const int side = row.arrows ? 64 : 22;
        // The label has what the value leaves; a value that would leave too little is cut from its front.
        const int label_room = std::max(160, w - (lx - x) - 40 - side - std::min(value_w, w / 2));
        const std::string label = font.Truncate(row.label, 19, label_room);
        font.Draw(c, lx, CenterBaseline(ry, kRowH, 19), label, 19, kColText);
        const int room = w - (lx - x) - font.Measure(label, 19) - 40 - side;
        const std::string value = font.TruncateFront(row.value, 19, std::max(60, room));
        const int vw = font.Measure(value, 19);
        int vx = x + w - 22 - vw;
        if (row.arrows) {
            vx -= 30;
            const u32 arrow = focused ? kColText : kColTextDim;
            font.Draw(c, vx - 26, CenterBaseline(ry, kRowH, 19), "<", 19, arrow);
            font.Draw(c, x + w - 22 - font.Measure(">", 19), CenterBaseline(ry, kRowH, 19), ">", 19, arrow);
        }
        font.Draw(c, vx, CenterBaseline(ry, kRowH, 19), value, 19, kColAccent);
    }
    if (visible < count) {
        // More rows than fit: a bar at the right says where in the list we are.
        const int track_h = visible * (kRowH + kRowGap) - kRowGap;
        const int thumb_h = std::max(24, track_h * visible / count);
        const int thumb_y = y + (track_h - thumb_h) * first / (count - visible);
        c.FillRoundRect(x + w + 9, y, 4, track_h, 2, kColSurface);
        c.FillRoundRect(x + w + 9, thumb_y, 4, thumb_h, 2, kColTextDim);
    }
}

void App::DrawHelp(Canvas& c, int x, int y, int w, const std::string& text) {
    for (const std::string& line : WrapLines(font, text, 16, w)) {
        font.Draw(c, x, y, line, 16, kColTextDim);
        y += 21;
    }
}

void App::DrawHints(Canvas& c, const std::vector<std::pair<const char*, const char*>>& hints, int primary) {
    int total = 0;
    for (const auto& [hint, label] : hints) {
        total += PillWidth(font, hint, label) + 10;
    }
    int px = (c.Width() - (total - 10)) / 2;
    const int y = c.Height() - 22 - 30 - 17;
    int at = 0;
    for (const auto& [hint, label] : hints) {
        px += DrawPill(c, font, px, y, hint, label, at++ == primary) + 10;  // (the action to use, in the accent colour)
    }
}

void App::DrawGameHead(Canvas& c, int x, int y, int w, const Game& game, const char* section) {
    c.FillRoundRect(x, y, w, 96, 16, kColRail);
    c.FillRect(x, y + 80, w, 16, kColRail);
    c.FillRect(x, y + 96, w, 1, kColLine);
    // The game: its icon, its name, and what the file says of it (or which of its pages this is).
    int tx = x + 28;
    if (!game.icon.empty()) {
        c.BlitIcon(game.icon, game.icon_size, x + 24, y + 16, 64);
        tx = x + 24 + 64 + 18;
    }
    font.Draw(c, tx, y + 44, font.Truncate(game.title, 26, x + w - 28 - tx), 26, kColText);
    std::string under = section ? section : game.publisher;
    if (!section) {
        for (const std::string& more : {game.version.empty() ? std::string{} : "v" + game.version, game.note}) {
            if (!more.empty()) {
                under += (under.empty() ? "" : "   ") + more;
            }
        }
    }
    font.Draw(c, tx, y + 72, font.Truncate(under, 17, x + w - 28 - tx), 17, section ? kColAccent : kColTextDim);
}

void App::DrawSheet(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 26, h = 610;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, sheet_layered ? "Start settings (LayeredFS)" : nullptr);

    const std::vector<Row> rows = SheetRows();
    int top = y + 96 + 12;
    const bool warn = HostNeedsWarning(host);
    if (warn && !sheet_layered) {
        top += DrawBanner(c, font, x + 28, top, w - 56, HostWarningTitle(host), HostWarningBody(host)) + 10;
    }
    if (sheet_layered) {
        // the screen before the start: what it would do, its warnings first (nx2-layered's)
        const auto kb = [](std::uint64_t b) { return std::to_string(b >> 10) + " KB"; };
        std::string head, body;
        if (!lfs.usable) {
            head = "This kaiHEN can't start it", body = lfs.why;
        } else if (!preview.ok) {
            head = "No title to run it in place of", body = preview.why;
        } else if (preview.standin_old == 2) {
            head = "The service stand-in on the card is an earlier one";
            body = "It closes a Switch 2 game as it starts, so this one isn't started with it. Copy standin.nso from this version's zip "
                   "to /nx2-flow/ (it isn't part of nx2-flow.nro), or set Service stand-in to Off.";
        } else if (preview.small == 1) {
            head = "The title's save is smaller than the game's";
            body = preview.name + "'s save (" + kb(preview.save) + ", journal " + kb(preview.journal) + ") is smaller than this game asks for (" +
                   kb(preview.need) + ", journal " + kb(preview.need_journal) + (preview.note == 1 ? ", as taken from its saves on the card" : "") +
                   "): the game may close when it saves. Y enlarges it (it asks first); + starts it all the same; or choose another title.";
        } else if (preview.small == 2) {
            head = "How large a save this game needs isn't known";
            body = "Its files have no control data, and it has no saves on the card yet. It saves into " + preview.name + "'s" +
                   (preview.save ? " (" + kb(preview.save) + ", journal " + kb(preview.journal) + ")" : std::string{}) +
                   ": if that is too small, the game closes with an error when it saves. Y enlarges it to " +
                   std::to_string(preview.need >> 20) + " MB, journal " + std::to_string(preview.need_journal >> 20) +
                   " MB, which most games fit in (it asks first); + starts it all the same; or choose a title with a larger save.";
        } else if (!preview.services.empty()) {
            head = "The title doesn't allow services this game uses";
            body = preview.name + " doesn't allow: " + preview.services + ". The game runs with that title's permissions, so it is "
                   "refused them, and it may close with an error when it uses one (ngc:u, for one, checks a name as it is entered). "
                   "+ starts it all the same; or choose another title.";
            if (game->kind != 4 && !standin_on(Value(game_cfg, "standin"), game->kind ? game->kind : 1)) {
                // (the stand-in answers them: said first, as it is what to do)
                body = "Set Service stand-in to On (the first row): those services are then answered instead of refused. " + body;
            }
        } else if (preview.bits_unknown) {
            head = "Is that title a 32-bit game?";
            body = "Whether " + preview.name + " is 32-bit can't be read on this console. This game is 32-bit, and in place of a 64-bit "
                   "title the console closes it with an error as it starts (nothing is damaged). Start asks once more.";
        } else if (preview.standin_old) {
            // (last: the ones above are about this game, and a start from here takes them as read)
            head = "The service stand-in on the card is an earlier one";
            body = "Copy standin.nso from this version's zip to /nx2-flow/ (it isn't part of nx2-flow.nro). This game can be started all "
                   "the same.";
        }
        if (!head.empty()) {
            top += DrawBanner(c, font, x + 28, top, w - 56, head, body) + 10;
        } else {
            const std::string line = preview.self ? "The same game is installed: it runs in place of itself. Recommended: the console's saves."
                                     : (preview.random ? "At random, for example: " : "Runs in place of: ") + preview.name +
                                           (game->kind == 4 || game->kind == 1
                                                ? (preview.bits == 64 ? " (64-bit)" : preview.bits == 32 ? " (32-bit)" : " (32/64-bit not read)")
                                                : "") +
                                           (preview.card_out ? " (its game card isn't in: it is set up, then started from HOME)" : "");
            font.Draw(c, x + 34, top + 18, font.Truncate(line, 16, w - 68), 16, preview.self ? kColAccent : kColTextDim);
            top += 32;
        }
    }
    if (sheet_layered && lfs.usable && preview.ok && !preview.self &&
        standin_on(Value(game_cfg, "standin"), game->kind ? game->kind : 1)) {
        // (said where it is seen: the one thing to change when a game closes as it starts)
        c.FillRoundRect(x + 28, top, w - 56, 32, 8, kColWarnBg);
        font.Draw(c, x + 42, top + 21,
                  font.Truncate("If the game closes with an error as it starts: set Service stand-in to Off, and start it again.", 15, w - 84),
                  15, kColWarnText);
        top += 40;
    }
    // (as many rows as fit above the help's two lines and the facts at the bottom; the rest scroll)
    // (the screen before a start: its button stays at the bottom, out of the list, so that the rows show from the first one
    // whatever warning is over them. It is still the last place the focus goes to: Down from the last row)
    const bool button = sheet_layered && !rows.empty() && rows.back().primary;
    std::vector<Row> list = rows;
    if (button) {
        list.pop_back();
    }
    const int button_y = y + h - 16 - kRowH;
    const int bottom = button ? button_y - 6 : sheet_layered ? y + h - 14 : y + h - 124; // (no facts at the bottom before a start)
    const int visible = std::max(3, (bottom - top - 58) / (kRowH + kRowGap));
    const bool on_button = button && sheet_cursor >= static_cast<int>(list.size());
    DrawRows(c, x + 28, top, w - 56, list, on_button ? -1 : sheet_cursor, visible);
    if (button) {
        DrawRows(c, x + 28, button_y, w - 56, std::vector<Row>{rows.back()}, on_button ? 0 : -1, 1);
    }
    const int shown = visible > 0 ? std::min(static_cast<int>(list.size()), visible) : static_cast<int>(list.size());
    if (sheet_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, top + shown * (kRowH + kRowGap) + 12, w - 68, rows[sheet_cursor].help);
    }

    const int id = sheet_cursor < static_cast<int>(rows.size()) ? rows[sheet_cursor].id : -1;
    const bool opens = id == kSheetSaves || id == kSheetAdvanced || id == kSheetViewLog || id == kSheetPlace;
    if (sheet_layered && preview.ok && preview.small) {
        DrawHints(c, {{"+", "Start Game"}, opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"Y", "Enlarge its save"}, {"B", "Back"}}, 0);
        return;
    }
    if (sheet_layered) {
        if (id == kSheetGo) {
            DrawHints(c, {{"A", "Start Game"}, {"B", "Back"}}, 0);
            return;
        }
        DrawHints(c, {{"+", "Start Game"}, opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"B", "Back"}}, 0);
        return;
    }
    // Where the game's things are on the card.
    c.FillRect(x + 28, y + h - 124, w - 56, 1, kColLine);
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const auto there = [&](const std::string& path, const char* yes, const char* no) {
        return path + "   " + (Exists(path) ? yes : no);
    };
    const std::pair<const char*, std::string> facts[] = {
        {"Folder", folder + "/"},
        {"Log", there(folder + "/log.txt", "", "(none yet)")},
        {"Crash report", there(folder + "/crash.txt", "(a run ended badly: the file to send with a report)", "(none)")},
        {"Saved data", there(SlotDir(*game, SlotInUse()), "", "(none yet)")},
        {"File", game->path + "   " + HumanSize(game->size)},
    };
    int fy = y + h - 102;
    for (int k = 0; k < 5; ++k) {
        const auto& [label, value] = facts[k];
        font.Draw(c, x + 34, fy, label, 15, kColTextDim);
        const u32 val_col = (k == 2 && has_crash) ? kColWarnText : kColText;
        font.Draw(c, x + 34 + 130, fy, font.TruncateFront(value, 15, w - 68 - 130), 15, val_col);
        fy += 22;
    }
    DrawHints(c, {opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"X", "Check file"}, {"B", "Back"}});
}

void App::DrawHealth(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Container check");

    int top = y + 96 + 18;
    const Nup::HealthReport& r = health_report;
    if (r.status == Nup::HealthStatus::Ok) {
        c.FillRoundRect(x + 28, top, w - 56, 66, 10, kColSurface);
        DrawIcon(c, Icon::Check, x + 56.0f, top + 33.0f, 26.0f, kColAccent);
        font.Draw(c, x + 84, top + 30, r.summary, 19, kColText);
        font.Draw(c, x + 84, top + 53, "All referenced tables and file data are present on the card.", 15, kColTextDim);
        top += 66 + 18;
    } else {
        const std::string banner_text = !r.issues.empty() ? r.issues.front() : r.advice;
        top += DrawBanner(c, font, x + 28, top, w - 56, r.summary, banner_text) + 18;
    }

    // Structured container facts.
    std::vector<std::pair<const char*, std::string>> facts;
    std::string container_val = Nup::FormatBytes(r.total_size);
    if (r.parts > 1) {
        container_val += " in " + std::to_string(r.parts) + " parts";
        if (r.mismatched_part > 0) {
            container_val += " (part " + std::to_string(r.mismatched_part) + " size differs)";
        }
    } else if (r.parts == 1) {
        container_val += " (single file)";
    }
    facts.push_back({"Container", container_val});

    if (r.packages > 0) {
        facts.push_back({"Contents", Count(r.packages, "package", "packages") + ", " +
                                         Count(static_cast<std::size_t>(r.dirs), "folder", "folders") + ", " +
                                         Count(static_cast<std::size_t>(r.files), "file", "files")});
    }

    if (r.furthest_data > 0) {
        std::string reach = Nup::FormatBytes(r.furthest_data) + " of " + Nup::FormatBytes(r.total_size);
        reach += r.missing_bytes > 0 ? "   (" + Nup::FormatBytes(r.missing_bytes) + " missing)" : "   (complete)";
        facts.push_back({"Data reach", reach});
    }

    if (r.packages > 0) {
        std::string comp;
        if (r.files == 0) {
            comp = "No file entries";
        } else if (r.zstd_files == 0 && r.lz4b_files == 0 && r.unknown_codec_files == 0) {
            comp = "None (" + Count(static_cast<std::size_t>(r.raw_files), "file", "files") + " stored)";
        } else {
            if (r.lz4b_files > 0) {
                comp = Count(static_cast<std::size_t>(r.lz4b_files), "LZ4B file", "LZ4B files") + " (" +
                       Nup::FormatBytes(r.lz4b_packed_bytes) + " -> " + Nup::FormatBytes(r.lz4b_unpacked_bytes) + ")";
            }
            if (r.zstd_files > 0) {
                if (!comp.empty()) {
                    comp += ", ";
                }
                comp += Count(static_cast<std::size_t>(r.zstd_files), "Zstd file", "Zstd files") + " (" +
                        Nup::FormatBytes(r.zstd_packed_bytes) + " -> " + Nup::FormatBytes(r.zstd_unpacked_bytes) + ")";
            }
            if (r.raw_files > 0) {
                if (!comp.empty()) {
                    comp += ", ";
                }
                comp += std::to_string(r.raw_files) + " stored";
            }
        }
        facts.push_back({"Compression", comp});
    }

    if (r.zstd_files > 0) {
        std::string largest = Nup::FormatBytes(r.largest_zstd_unpacked) + " unpacked (" +
                              Nup::FormatBytes(r.largest_zstd_packed) + " packed)";
        if (!r.largest_zstd_name.empty()) {
            largest += "   " + r.largest_zstd_name;
        }
        facts.push_back({"Largest Zstd", largest});
    }

    for (const auto& [label, value] : facts) {
        font.Draw(c, x + 34, top + 16, label, 16, kColTextDim);
        font.Draw(c, x + 34 + 140, top + 16, font.Truncate(value, 16, w - 68 - 140), 16, kColText);
        top += 28;
    }

    // Extra issues and actionable advice, clipped cleanly above the card footer.
    const int footer_limit = y + h - 46;
    if (!r.advice.empty() || r.issues.size() > 1) {
        top += 10;
        if (top + 24 < footer_limit) {
            c.FillRect(x + 28, top, w - 56, 1, kColLine);
            top += 24;
            for (std::size_t k = 1; k < r.issues.size() && top < footer_limit; ++k) {
                for (const std::string& line : WrapLines(font, "- " + r.issues[k], 16, w - 68)) {
                    if (top >= footer_limit) {
                        break;
                    }
                    font.Draw(c, x + 34, top, line, 16, kColWarnText);
                    top += 21;
                }
            }
            if (!r.advice.empty() && top < footer_limit) {
                for (const std::string& line : WrapLines(font, r.advice, 16, w - 68)) {
                    if (top >= footer_limit) {
                        break;
                    }
                    font.Draw(c, x + 34, top, line, 16, kColTextDim);
                    top += 21;
                }
            }
        }
    }

    font.Draw(c, x + 34, y + h - 22, font.TruncateFront(game->path, 16, w - 68), 16, kColTextDim);
    DrawHints(c, {{"B", "Back"}});
}

void App::DrawAdvanced(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Advanced options");
    int top = y + 96 + 18;
    top += DrawBanner(c, font, x + 28, top, w - 56, "These can keep a game from starting",
                      "Change them only if you know what they do. A game that no longer starts is put right by setting both back to "
                      "automatic.") +
           18;
    const std::vector<Row> rows = AdvancedRows();
    DrawRows(c, x + 28, top, w - 56, rows, advanced_cursor);
    DrawHelp(c, x + 34, top + static_cast<int>(rows.size()) * (kRowH + kRowGap) + 12, w - 68, rows[advanced_cursor].help);
    font.Draw(c, x + 34, y + h - 24, font.TruncateFront("Written to " + game->Folder() + "/game.cfg", 16, w - 68), 16, kColTextDim);
    DrawHints(c, {{"< >", "Change"}, {"X", "Automatic"}, {"B", "Back"}});
}

void App::DrawSaves(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Saved data");
    const std::vector<Row> rows = SaveRows();
    const int rows_y = y + 96 + 18;
    DrawRows(c, x + 28, rows_y, w - 56, rows, saves_cursor, kSavesVisible);
    const int shown = std::min(static_cast<int>(rows.size()), kSavesVisible);
    if (saves_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, rows_y + shown * (kRowH + kRowGap) + 12, w - 68, rows[saves_cursor].help);
    }
    font.Draw(c, x + 34, y + h - 24, "The slot in use is the one the game reads and writes the next time it runs.", 16, kColTextDim);
    if (saves_cursor < static_cast<int>(save_slots.size())) {
        DrawHints(c, {{"A", "Use this slot"}, {"X", "Delete"}, {"B", "Back"}});
    } else {
        DrawHints(c, {{"A", "Make it"}, {"B", "Back"}});
    }
}

void App::DrawSettings(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 30, h = 598;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Settings", 26, kColText);
    const std::string version = std::string{kName} + " " + kVersion;
    font.Draw(c, x + w - 28 - font.Measure(version, 16), y + 44, version, 16, kColTextDim);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    const std::vector<Row> rows = SettingsRows();
    const int rows_y = y + 76;
    DrawRows(c, x + 28, rows_y, w - 56, rows, mode == Mode::Settings ? settings_cursor : -1, kSettingsVisible);
    // (a row's help of more than two lines takes the room of the two lines about the host and the loader)
    bool room = true;
    if (settings_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, rows_y + kSettingsVisible * (kRowH + kRowGap) + 14, w - 68, rows[settings_cursor].help);
        room = WrapLines(font, rows[settings_cursor].help, 16, w - 68).size() <= 2;
    }
    if (const std::string host_line = FormatHostSummary(host); room && !host_line.empty()) {
        font.Draw(c, x + 34, y + h - 38, font.Truncate(host_line, 15, w - 68), 15, HostNeedsWarning(host) ? kColWarnText : kColTextDim);
    }
    if (room) {
        const std::string loader = std::string{"Game loader   "} + kGameNro + (Exists(kGameNro) ? "" : "   (NOT THERE: games can't be started)");
        font.Draw(c, x + 34, y + h - 16, font.TruncateFront(loader, 15, w - 68), 15, Exists(kGameNro) ? kColTextDim : kColError);
    }
    if (mode == Mode::Settings) {
        DrawHints(c, {{"< >", "Change"}, {"A", "Open"}, {"B", "Back"}});
    }
}

void App::DrawPicker(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 760, x = (W - w) / 2, y = 60, h = 540;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 44, "Games folder", 24, kColText);
    const std::string here = picker_path.empty() ? "/" : picker_path;
    font.Draw(c, x + 28, y + 74, font.TruncateFront(here, 18, w - 56), 18, kColAccent);
    const std::string found = Count(static_cast<std::size_t>(picker_nups), "game here", "games here");
    font.Draw(c, x + w - 28 - font.Measure(found, 16), y + 44, found, 16, picker_nups ? kColText : kColTextDim);
    c.FillRect(x + 28, y + 90, w - 56, 1, kColLine);

    const int count = static_cast<int>(picker_folders.size());
    const int first = std::clamp(picker_cursor - kPickerRows / 2, 0, std::max(0, count - kPickerRows));
    const int row_h = 44;
    for (int k = 0; k < kPickerRows && first + k < count; ++k) {
        const int index = first + k;
        const int ry = y + 104 + k * (row_h + 6);
        if (index == picker_cursor) {
            DrawFocusRing(c, x + 28, ry, w - 56, row_h, 9, time, kColSurfaceHi);
        } else {
            c.FillRoundRect(x + 28, ry, w - 56, row_h, 9, kColSurface);
        }
        font.Draw(c, x + 50, CenterBaseline(ry, row_h, 18), font.Truncate(picker_folders[index], 18, w - 120), 18, kColText);
    }
    if (count == 0) {
        font.Draw(c, x + 34, y + 140, "No folders in this one.", 18, kColTextDim);
    } else if (count > kPickerRows) {
        const std::string more = std::to_string(picker_cursor + 1) + " of " + std::to_string(count);
        font.Draw(c, x + w - 28 - font.Measure(more, 15), y + h - 18, more, 15, kColTextDim);
    }
    DrawHints(c, {{"A", "Open"}, {"X", "Use this folder"}, {"B", picker_path.empty() ? "Cancel" : "Up"}});
}

void App::DrawTransfer(Canvas& c) {
    const Transfer::State state = Transfer::Look();
    const int W = c.Width();
    const int w = 1140, x = (W - w) / 2, y = 30, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Receive files from a computer", 26, kColText);
    const std::string version = std::string{kName} + " " + kVersion;
    font.Draw(c, x + w - 28 - font.Measure(version, 16), y + 44, version, 16, kColTextDim);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    // Where to send: the one thing the person at the computer has to read off this screen.
    if (address.empty()) {
        font.Draw(c, x + 28, y + 118, "This console is on no network", 30, kColError);
        font.Draw(c, x + 28, y + 150, "Connect it to one in the console's settings: its address then shows here.", 17, kColTextDim);
    } else {
        font.Draw(c, x + 28, y + 92, "Send to", 16, kColTextDim);
        font.Draw(c, x + 28, y + 140, address, 44, kColAccent);
        const int after = x + 28 + font.Measure(address, 44) + 18;
        font.Draw(c, after, y + 140, "port " + std::to_string(Transfer::kPort), 20, kColTextDim);
        const char* how[] = {"The program that sends to Toronja Transfer sends here:", "the same port, the same commands."};
        for (int k = 0; k < 2; ++k) {
            font.Draw(c, x + w - 28 - font.Measure(how[k], 16), y + 112 + k * 22, how[k], 16, kColTextDim);
        }
    }

    // What is happening.
    std::string doing = !state.running ? "Not listening" : !state.listening ? "Opening the port..." : "Waiting for a computer...";
    if (state.busy) {
        doing = state.current;
    } else if (state.connected) {
        doing = "A computer is connected";
    }
    font.Draw(c, x + 28, y + 196, font.TruncateFront(doing, 20, w - 56), 20, kColText);
    const int bar_x = x + 28, bar_y = y + 212, bar_w = w - 56, bar_h = 16;
    c.FillRoundRect(bar_x, bar_y, bar_w, bar_h, bar_h / 2, kColSurface);
    if (state.busy && state.total > 0) {
        const double part = std::min(1.0, static_cast<double>(state.done) / static_cast<double>(state.total));
        const int filled = std::max(bar_h, static_cast<int>(bar_w * part));
        c.FillRoundRect(bar_x, bar_y, filled, bar_h, bar_h / 2, kColAccent);
        const std::string amount = HumanSize(state.done) + " of " + HumanSize(state.total) + "   " + std::to_string(static_cast<int>(part * 100)) + "%";
        font.Draw(c, bar_x, bar_y + 42, amount, 17, kColText);
        const std::string pace = Megabytes(transfer_speed) + "/s";
        font.Draw(c, bar_x + bar_w - font.Measure(pace, 17), bar_y + 42, pace, 17, kColText);
        // How many blocks wait for the card: full means the card is what holds the pace.
        const std::string waiting = "Waiting for the card: " + std::to_string(state.queue_now) + " of " + std::to_string(state.queue_size) + " blocks";
        const int mid = bar_x + (bar_w - font.Measure(waiting, 16)) / 2;
        font.Draw(c, mid, bar_y + 42, waiting, 16, kColTextDim);
    }

    // The session, and how the receiver is set.
    const std::string session = "Since the menu was opened: " + Count(state.files, "file", "files") + ", " + HumanSize(state.bytes);
    font.Draw(c, x + 28, y + 292, session, 16, kColTextDim);
    const std::string set = "Blocks of " + std::to_string(transfer_block_kb) + " KB, a queue of " + std::to_string(transfer_queue) + ", " +
                            (transfer_kbps > 0 ? "at most " + CapText(transfer_kbps) : std::string{"no limit"});
    font.Draw(c, x + w - 28 - font.Measure(set, 16), y + 292, set, 16, kColTextDim);
    c.FillRect(x + 28, y + 306, w - 56, 1, kColLine);

    int ly = y + 334;
    for (const std::string& line : state.lines) {
        font.Draw(c, x + 28, ly, font.Truncate(line, 15, w - 56), 15, kColText);
        ly += 25;
    }
    font.Draw(c, x + 28, y + h - 20, "Every large file's figures are kept in /nx2-flow/transfer.log; the receiver's numbers are in /nx2-flow/menu.cfg.", 15,
              kColTextDim);
    DrawHints(c, {{"B", "Back"}});
}

void App::DrawLogViewer(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 1140, x = (W - w) / 2, y = 30, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);

    int tx = x + 28;
    if (log_is_crash) {
        DrawIcon(c, Icon::Warning, x + 42.0f, y + 36.0f, 24.0f, kColWarnText);
        tx += 34;
    }
    const char* title = log_is_crash ? "Crash report" : "Last log";
    font.Draw(c, tx, y + 46, title, 26, kColText);

    const std::string meta = game->title + " \xC2\xB7 " + (log_is_crash ? "crash.txt" : "log.txt") +
                             (log_preview.ok ? " \xC2\xB7 " + HumanSize(log_preview.file_size) : "");
    const int meta_room = w - (tx - x) - font.Measure(title, 26) - 56;
    if (meta_room > 120) {
        const std::string shown_meta = font.Truncate(meta, 15, meta_room);
        font.Draw(c, x + w - 28 - font.Measure(shown_meta, 15), y + 44, shown_meta, 15, kColTextDim);
    }
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    const int pane_x = x + 24, pane_y = y + 76, pane_w = w - 48, pane_h = h - 118;
    c.FillRoundRect(pane_x, pane_y, pane_w, pane_h, 10, kColSurface);

    const int total = static_cast<int>(log_wrapped.size());
    if (!log_preview.ok) {
        font.Draw(c, pane_x + 20, pane_y + 42, log_preview.error, 17, kColError);
    } else if (log_preview.empty || total == 0) {
        font.Draw(c, pane_x + 20, pane_y + 42, "This file is empty.", 17, kColTextDim);
    } else {
        const int line_w = pane_w - 48;
        int ly = pane_y + 28;
        for (int k = 0; k < kLogVisible && log_scroll + k < total; ++k) {
            const std::string& line = log_wrapped[log_scroll + k];
            if (!line.empty()) {
                u32 col = kColText;
                if (line.rfind("--- ", 0) == 0) {
                    col = kColAccent;
                } else if (log_is_crash && (line.rfind("ended:", 0) == 0 || line.rfind("console's record:", 0) == 0)) {
                    col = kColWarnText;
                }
                font.Draw(c, pane_x + 16, ly, font.Truncate(line, 15, line_w), 15, col);
            }
            ly += 21;
        }
        if (total > kLogVisible) {
            const int track_h = pane_h - 24;
            const int thumb_h = std::max(24, track_h * kLogVisible / total);
            const int max_scroll = std::max(1, total - kLogVisible);
            const int thumb_y = pane_y + 12 + (track_h - thumb_h) * log_scroll / max_scroll;
            c.FillRoundRect(pane_x + pane_w - 12, pane_y + 12, 4, track_h, 2, kColBg);
            c.FillRoundRect(pane_x + pane_w - 12, thumb_y, 4, thumb_h, 2, kColTextDim);
        }
    }

    const std::string footer_left = log_card_path + (log_preview.truncated ? "   (header + last 120 lines)" : "");
    std::string footer_right;
    if (log_preview.ok && total > 0) {
        const int first_line = log_scroll + 1;
        const int last_line = std::min(total, log_scroll + kLogVisible);
        footer_right = "Lines " + std::to_string(first_line) + "-" + std::to_string(last_line) + " of " + std::to_string(total);
    }
    const int right_w = footer_right.empty() ? 0 : font.Measure(footer_right, 15) + 24;
    font.Draw(c, x + 28, y + h - 16, font.TruncateFront(footer_left, 15, w - 56 - right_w), 15, kColTextDim);
    if (!footer_right.empty()) {
        font.Draw(c, x + w - 28 - font.Measure(footer_right, 15), y + h - 16, footer_right, 15, kColTextDim);
    }

    std::vector<std::pair<const char*, const char*>> hints = {{"Up Down", "Scroll"}, {"L R", "Page"}};
    if (log_can_switch) {
        hints.push_back({"X", log_is_crash ? "Last log" : "Crash report"});
    }
    hints.push_back({"B", "Back"});
    DrawHints(c, hints);
}

void App::DrawAsk(Canvas& c) {
    Dim(c);
    const int W = c.Width(), H = c.Height();
    const int w = 680;
    const std::vector<std::string> lines = WrapLines(font, ask_text, 18, w - 64);
    const int h = 84 + static_cast<int>(lines.size()) * 25 + 76;
    const int x = (W - w) / 2, y = (H - h) / 2;
    c.FillRoundRect(x - 2, y - 2, w + 4, h + 4, 18, ask_warning ? kColWarnText : kColLine);
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    int tx = x + 32;
    if (ask_warning) {
        DrawIcon(c, Icon::Warning, x + 46.0f, y + 44.0f, 28.0f, kColWarnText);
        tx += 38;
    }
    font.Draw(c, tx, y + 54, font.Truncate(ask_title, 24, x + w - 32 - tx), 24, ask_warning ? kColWarnText : kColText);
    int ty = y + 94;
    for (const std::string& line : lines) {
        font.Draw(c, x + 32, ty, line, 18, kColText);
        ty += 25;
    }
    int total = PillWidth(font, "B", ask_no);
    if (!ask_yes.empty()) {
        total += PillWidth(font, "A", ask_yes) + 12;
    }
    if (!ask_x.empty()) {
        total += PillWidth(font, "X", ask_x) + 12;
    }
    int px = x + (w - total) / 2;
    ask_hits.clear();
    const int py = y + h - 56;
    if (!ask_yes.empty()) {
        const int pw = DrawPill(c, font, px, py, "A", ask_yes, true);
        ask_hits.push_back({px, py - 6, px + pw, py + 46, 'a'});
        px += pw + 12;
    }
    if (!ask_x.empty()) {
        const int pw = DrawPill(c, font, px, py, "X", ask_x, ask_yes.empty());
        ask_hits.push_back({px, py - 6, px + pw, py + 46, 'x'});
        px += pw + 12;
    }
    const int bw = DrawPill(c, font, px, py, "B", ask_no, false);
    ask_hits.push_back({px, py - 6, px + bw, py + 46, 'b'});
}

void App::DrawUnpack(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 150, h = 330;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, unpacking, !dumping ? "Unpacking for LayeredFS" : dump_xci ? "Backing up the game card" : "Backing up the game card for LayeredFS");
    const Extract::Progress p = Extract::Look();
    const double part = p.total ? std::min(1.0, static_cast<double>(p.done) / static_cast<double>(p.total)) : 0.0;
    int ty = y + 96 + 46;
    font.Draw(c, x + 34, ty, font.Truncate(p.stage, 20, w - 68), 20, kColText);
    ty += 26;
    const int bx = x + 34, bw = w - 68;
    c.FillRoundRect(bx, ty, bw, 14, 7, kColRail);
    if (part > 0.0) {
        c.FillRoundRect(bx, ty, std::max(14, static_cast<int>(bw * part)), 14, 7, kColAccent);
    }
    ty += 44;
    const float seconds = time - unpack_since;
    std::string said = HumanSize(p.done) + " of " + HumanSize(p.total);
    if (seconds > 2.0f && p.done) {
        const double rate = static_cast<double>(p.done) / seconds;
        said += "   " + Megabytes(rate) + "/s";
        if (part > 0.02 && part < 1.0) {
            const int left = static_cast<int>(static_cast<double>(p.total - std::min(p.total, p.done)) / rate);
            said += "   about " + (left >= 60 ? std::to_string(left / 60) + " min" : std::to_string(left) + " s") + " left";
        }
    }
    font.Draw(c, x + 34, ty, said, 17, kColTextDim);
    ty += 30;
    font.Draw(c, x + 34, ty, font.TruncateFront(unpack_into + (dumping && dump_xci ? "" : "/"), 15, w - 68), 15, kColTextDim);
    DrawHints(c, {{"B", "Stop"}});
}

void App::DrawBusy(Canvas& c) {
    Dim(c);
    const int size = 22;
    const std::string text = font.Truncate(busy, size, c.Width() - 200);
    const int w = font.Measure(text, size) + 80, h = 90;
    const int x = (c.Width() - w) / 2, y = (c.Height() - h) / 2;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 40, CenterBaseline(y, h, size), text, size, kColText);
}

void App::DrawNotice(Canvas& c) {
    if (notice_left <= 0.0f || notice.empty()) {
        return;
    }
    const int size = 18;
    const std::string text = font.Truncate(notice, size, c.Width() - 160);
    const int w = font.Measure(text, size) + 44, h = 44;
    // Under the top line on the shelf; over the bar of buttons when a panel is up (which has the top).
    const int x = (c.Width() - w) / 2, y = mode == Mode::Shelf ? 66 : c.Height() - 22 - 30 - 22;
    c.FillRoundRect(x, y, w, h, h / 2, notice_error ? kColWarnBg : kColSurfaceHi);
    font.Draw(c, x + 22, CenterBaseline(y, h, size), text, size, notice_error ? kColWarnText : kColText);
}

} // namespace Flow

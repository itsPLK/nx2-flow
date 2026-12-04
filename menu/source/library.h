// SPDX-License-Identifier: GPL-2.0-or-later

// The card as the menu sees it: where things are (docs/layout.md), the two kinds of settings
// file, and the list of games: one for each NUP container in the games folder and in the
// folders inside it, whether the container is one file or was cut in parts (nup.h).

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "ui_views.h"

namespace Flow {

// What is where, as paths of the card ("/nx2-flow/..."). The card itself is CardRoot():
// "sdmc:" on the console, a folder on a PC (the previews).
inline constexpr const char* kName = "nx2-flow";
inline constexpr const char* kHome = "/nx2-flow";
inline constexpr const char* kDefaultGames = "/nx2-flow/games";
inline constexpr const char* kCovers = "/nx2-flow/covers";
inline constexpr const char* kPcGames = "/nx2-flow/pc";     // (the card's side of the games on a PC: Game::net_host)
inline constexpr const char* kUsbGames = "/nx2-flow/usb";   // (the card's side of the games on a USB drive: Game::usb_image)
inline constexpr const char* kCache = "/nx2-flow/cache";
inline constexpr const char* kMenuCfg = "/nx2-flow/menu.cfg";
inline constexpr const char* kMenuNro = "/switch/nx2-flow/nx2-flow.nro";
inline constexpr const char* kGameNro = "/switch/nx2-flow/nx2-game.nro";

const std::string& CardRoot();
void SetCardRoot(std::string root);
/// A path of the card as the C library takes it.
std::string OnCard(const std::string& card_path);

bool Exists(const std::string& card_path);
bool IsFolder(const std::string& card_path);
void MakeFolders(const std::string& card_path); // With every folder on the way.
/// The folders in a folder, by name; `files` too when it is given.
std::vector<std::string> ListFolders(const std::string& card_path,
                                     std::vector<std::string>* files = nullptr);

/// A settings file: lines of key=value. Reading a file that isn't there gives nothing.
using Settings = std::map<std::string, std::string>;
Settings ReadSettings(const std::string& card_path);
bool WriteSettings(const std::string& card_path, const Settings& values);

struct Game {
    /// One of the files the container is in.
    struct Part {
        std::string path; // As a path of the card.
        std::uint64_t size{};
    };

    /// What the game is on the card:
    ///   Nup     a NUP container (whole or in parts): the game loader runs it, or it is unpacked into a game folder for LayeredFS;
    ///   Nsp     an NSP file: it is unpacked into a game folder (with the console's keys), and runs through LayeredFS only;
    ///   Folder  a game folder (extract.h): exefs/ (or exefs.nsp) and romfs.bin (or romfs/), as kaiHEN's LayeredFS takes them,
    ///           unpacked here or copied from a computer. It runs through LayeredFS only.
    ///   Homebrew  a homebrew program (an NRO), as the homebrew menu lists them: started instead of the menu
    ///   Group     a folder of a view (views.txt): its games and programs, opened with A
    enum class Form { Nup, Nsp, Folder, Homebrew, Group };
    Form form{Form::Nup};
    int kind{};                   // 1 a compatibility-mode game, 2 a native game, 3 an enhanced edition, 4 a 32-bit
                                  // compatibility-mode game; 0 not known yet.
    int aspace{-1};               // A 32-bit game's address space (its main.npdm's flags, bits 1-3); -1 not known.
    std::uint64_t save_size{};    // A user's save, and its journal, as the game asks (its control data); 0 when not known.
    std::uint64_t journal_size{};
    std::string update;           // Nsp: its update's NSP beside it (a path of the card), when there is one.
    bool card_dump{};             // Nsp: a game card's dump (XCI), not an NSP.
    // Folder: the same game's NUP, NSP or game card's dump, also on the card (listed with it, not by itself): to be deleted
    // when the user says so, or (a NUP) run by the game loader where LayeredFS can't be used.
    std::vector<Game> dups;
    bool Nx2Layered() const { return form == Form::Folder && path.rfind("/nx2/", 0) == 0; } // nx2-layered's own folder
    // Folder, on a USB drive (Settings > Games from): its RomFS image there ("usb:/<path>/romfs.bin") and its exefs/ there. `path`
    // is then its small folder on the card (kUsbGames/<name>): its code, name and icon, copied from the drive.
    std::string usb_image, usb_code;
    std::string net_host;  // (a game on a PC: usb_image and usb_code are its files there, this the PC's "address:port")
    bool OnUsb() const { return !usb_image.empty(); }

    // The container, as a path of the card: what the game loader is given to run it, and what
    // the game is known by here. A whole file; of a container cut in parts, the first part, or
    // the folder when the parts have no name of their own ("00", "01": the folder is the game).
    std::string path;
    std::string file;      // Its name alone.
    std::vector<Part> parts; // In their order; one for a whole file.
    std::string own_folder; // The folder that was listed as this game (it holds its parts and no other game); else empty.
    std::uint64_t size{};  // Of all the parts.
    std::int64_t mtime{};  // Of the part written last.
    std::uint64_t title_id{};
    std::string id;        // The title id, 16 hex digits, lower case: the game's folder's name.
    std::string title;
    std::string publisher;
    std::string version;
    std::string note;      // "1 update, 2 added contents" and the like.
    std::string error;     // Why it can't be started; empty when it can.
    std::string slot;      // The slot of saved data in use (game.cfg's "save"); empty: "default".
    // Homebrew: where its icon is in its NRO (a JPEG); Group: the paths of what is in it.
    std::uint64_t icon_at{}, icon_bytes{};
    std::vector<std::string> members;
    std::uint32_t tint{0xF2B53A}; // (Group: its colour, 0xRRGGBB, for the folder drawn when it has no picture of its own)
    bool IsGame() const { return form == Form::Nup || form == Form::Nsp || form == Form::Folder; }
    // The container's own icon: decoded when first shown.
    std::vector<SwitchFrontend::Ui::u32> icon;
    int icon_size{};
    bool icon_tried{};

    std::string Folder() const {
        return std::string{kHome} + "/" + id;
    }
};

/// Whether a folder is a game folder: its program (exefs/main, or exefs.nsp) and its files (romfs.bin, or romfs/).
bool IsGameFolder(const std::string& card_path);
/// The size of a game folder's romfs.bin (a path of the card): one file, or a folder of parts (romfs.bin/00, 01, ..., as kaiHEN
/// reads them: up to the first that isn't there). 0 when there is none.
std::uint64_t RomfsBytes(const std::string& card_path);

/// A game folder's name for a game in `card_folder`: its title made fit for a folder of the card (one the card takes there, else
/// the title's ASCII alone), or `fallback` when nothing of it is left.
std::string FolderNameFor(const std::string& title, const std::string& fallback, const std::string& card_folder);

/// A game folder read as the shelf shows it (its info.txt, else nx2-layered's direct.txt, else its program): its title id and name.
Game FolderGame(const std::string& card_path);
/// The games of a folder and of the folders in it (a few levels down), by title. What was read
/// of each container is kept in a small file under kCache, by the container's name, size and
/// time: a library opens without reading the containers again.
std::vector<Game> ScanGames(const std::string& games_folder);
/// How many games are in a folder itself, not looking into the folders in it that aren't one.
int CountGames(const std::string& card_path);

/// The homebrew programs on the card as the homebrew menu lists them: the NROs in /switch/ and in its folders, each by
/// the title, author, version and icon its NRO holds (its file's name when it has none). The game loader and this menu
/// are left out.
std::vector<Game> ScanHomebrew();

/// A game's container deleted from the card: every part of it, and the folder that was the
/// game if nothing else is left in it. Its saved data and settings stay. False when a file
/// couldn't be deleted.
bool RemoveGame(const Game& game);
/// A file deleted, with its later parts when it is the first of a file in parts ("Game.nsp.001": .002, .003...).
bool RemoveWithParts(const std::string& card_path);

/// Decodes a game's icon if it hasn't been yet (from kCache/<id>.jpg). At most `budget` a call.
void LoadIcon(Game& game, int& budget);
/// Where a folder's picture is put (by hand, or by the companion): <this>/<its name>.png or .jpg, square (256x256 is plenty).
constexpr const char* kFolderIcons = "/nx2-flow/folders";
/// The colours a folder can be given (its name and 0xRRGGBB), the first the one it has until it is given another.
struct FolderColor {
    const char* name;
    std::uint32_t rgb;
};
inline constexpr FolderColor kFolderColors[] = {{"Yellow", 0xF2B53A}, {"Blue", 0x3D8BF2},   {"Green", 0x3DBE6A}, {"Red", 0xE5534B},
                                                {"Purple", 0x9B6BE8}, {"Pink", 0xEC6FB0},   {"Orange", 0xF28C38}, {"Teal", 0x2FB8B0},
                                                {"Grey", 0x8A939C},   {"Black", 0x3A3F47}};
/// A folder's colour from views.txt's words ("blue", "#3D8BF2"); the first of kFolderColors when it says none.
std::uint32_t FolderColorOf(const std::string& said);
/// A folder's name as a file's name there (characters a file's name can't have, as "_").
std::string FolderIconName(const std::string& folder);

/// The sets of mods a game has: the folders of <game folder>/modsets, by name.
std::vector<std::string> ModSets(const Game& game);

/// The slots of saved data a game has besides "default": the folders of <game folder>/saves.
std::vector<std::string> SaveSlots(const Game& game);
/// Where a slot's data is, as a path of the card. "" and "default" are <game folder>/save.
std::string SlotFolder(const Game& game, const std::string& slot);
/// A name as a slot may have it: letters, digits, spaces, "-", "_" and ".", at most 32 of
/// them, and not "default". Empty when nothing usable is left of what was typed.
std::string CleanSlotName(const std::string& typed);

/// A folder and everything in it, copied file-by-file via a `.tmp` staging file that is
/// flushed, closed and renamed into place so an interrupted or failed write never leaves a
/// half-written destination file. False, with why, when something couldn't be read or written.
bool CopyFolder(const std::string& from_card_path, const std::string& to_card_path, std::string& error);
/// A folder and everything in it, deleted.
bool RemoveFolder(const std::string& card_path);

std::string HumanSize(std::uint64_t bytes);

/// A game folder found on the USB drive: its folder there, its small folder on the card (kUsbGames/<name>), whether its
/// exefs/ is on the drive, and its romfs.bin's size.
struct UsbFound {
    std::string dir, home;
    bool code{};
    std::uint64_t size{};
};

} // namespace Flow

// SPDX-License-Identifier: GPL-2.0-or-later

#include "library.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <set>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "images.h"
#include "nup.h"

namespace Flow {
namespace {

std::string g_root = "sdmc:";

std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) {
        ++a;
    }
    return s.substr(a);
}

std::vector<std::string> Split(const std::string& line, char by) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t next = line.find(by, at);
        out.push_back(line.substr(at, next == std::string::npos ? next : next - at));
        if (next == std::string::npos) {
            break;
        }
        at = next + 1;
    }
    return out;
}

/// A line's text with nothing in it that would end the line or a field.
std::string Flat(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return s;
}

std::string Hex16(std::uint64_t v) {
    char text[20];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(v));
    return text;
}

} // namespace

const std::string& CardRoot() {
    return g_root;
}

void SetCardRoot(std::string root) {
    g_root = std::move(root);
}

std::string OnCard(const std::string& card_path) {
    return g_root + card_path;
}

bool Exists(const std::string& card_path) {
    struct stat st;
    return stat(OnCard(card_path).c_str(), &st) == 0;
}

bool IsFolder(const std::string& card_path) {
    struct stat st;
    return stat(OnCard(card_path.empty() ? "/" : card_path).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void MakeFolders(const std::string& card_path) {
    for (std::size_t at = 1; at <= card_path.size(); ++at) {
        if (at == card_path.size() || card_path[at] == '/') {
            mkdir(OnCard(card_path.substr(0, at)).c_str(), 0777);
        }
    }
}

std::vector<std::string> ListFolders(const std::string& card_path, std::vector<std::string>* files) {
    std::vector<std::string> folders;
    const std::string base = OnCard(card_path.empty() ? "/" : card_path);
    DIR* dir = opendir(base.c_str());
    if (!dir) {
        return folders;
    }
    while (const dirent* e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        struct stat st;
        const std::string full = base + (base.back() == '/' ? "" : "/") + name;
        if (stat(full.c_str(), &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            folders.push_back(name);
        } else if (files) {
            files->push_back(name);
        }
    }
    closedir(dir);
    const auto by_name = [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); };
    std::sort(folders.begin(), folders.end(), by_name);
    if (files) {
        std::sort(files->begin(), files->end(), by_name);
    }
    return folders;
}

Settings ReadSettings(const std::string& card_path) {
    Settings out;
    std::FILE* f = std::fopen(OnCard(card_path).c_str(), "rb");
    if (!f) {
        return out;
    }
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        const std::string text = Trim(line);
        const std::size_t eq = text.find('=');
        if (text.empty() || text[0] == '#' || eq == std::string::npos) {
            continue;
        }
        out[Trim(text.substr(0, eq))] = Trim(text.substr(eq + 1));
    }
    std::fclose(f);
    return out;
}

bool WriteSettings(const std::string& card_path, const Settings& values) {
    const std::size_t slash = card_path.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        MakeFolders(card_path.substr(0, slash));
    }
    std::FILE* f = std::fopen(OnCard(card_path).c_str(), "wb");
    if (!f) {
        return false;
    }
    for (const auto& [key, value] : values) {
        if (!value.empty()) {
            std::fprintf(f, "%s=%s\n", key.c_str(), value.c_str());
        }
    }
    return std::fclose(f) == 0;
}

std::string HumanSize(std::uint64_t bytes) {
    char text[32];
    if (bytes >= (1ull << 30)) {
        std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / (1ull << 30));
    } else if (bytes >= (1ull << 20)) {
        std::snprintf(text, sizeof text, "%u MB", static_cast<unsigned>(bytes >> 20));
    } else {
        std::snprintf(text, sizeof text, "%u KB", static_cast<unsigned>((bytes + 1023) >> 10));
    }
    return text;
}

namespace {

// How far below the games folder a game is looked for: a folder of games in it, a folder in
// that one. Not further: the folder chosen may be a large part of the card.
constexpr int kDeepest = 3;

/// A container as it was found, with nothing of it read yet.
struct Find {
    Nup::Found found;
    std::string own_folder; // The folder that was listed as this game, as a path of the card.
};

/// A game that isn't a NUP container: a game folder, or an NSP file (a path of the card), whole or in parts ("Game.nsp.001").
struct Other {
    std::string path;
    bool folder{};
    std::vector<Nup::Part> parts; // (in parts: them, as the C library takes them; empty for a whole file)
};

bool EndsWith(const std::string& name, const char* end) {
    const std::size_t n = std::strlen(end);
    return name.size() > n && Lower(name.substr(name.size() - n)) == end;
}

/// The containers in a folder and, `deeper` levels down, in the folders in it that aren't one
/// themselves. What a container is, whole or in parts, is for Nup::Entry to say.
/// taken: the files of the containers found until now (a part is listed once, with its first).
/// others: the game folders and NSP files met on the way.
void FindGames(const std::string& folder, int deeper, bool nameless_asked, std::vector<Find>& out, std::set<std::string>& taken,
               std::vector<Other>* others = nullptr) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(folder, &files);
    const std::string dir = OnCard(folder);
    const std::string here = folder == "/" ? std::string{} : folder;
    if (others) {
        for (const std::string& file : files) {
            if (EndsWith(file, ".nsp") || EndsWith(file, ".xci")) {
                others->push_back({here + "/" + file, false, {}});
                continue;
            }
            // (an NSP or a game card's dump in parts: listed by its first; its parts aren't asked about as a NUP's)
            std::vector<Nup::Part> parts;
            const int n = Nup::OtherEntry(dir, file, parts);
            if (n > 1) {
                for (const Nup::Part& part : parts) {
                    taken.insert(part.path);
                }
                others->push_back({here + "/" + file, false, std::move(parts)});
            } else if (n < 0) {
                taken.insert(dir + "/" + file);
            }
        }
    }
    const auto take = [&](Find& one) {
        if (taken.count(one.found.parts[0].path) != 0) {
            return;
        }
        for (const Nup::Part& part : one.found.parts) {
            taken.insert(part.path);
        }
        out.push_back(std::move(one));
    };
    for (const std::string& file : files) {
        // Every nameless file of a folder ("00", "01") is the same question, whether this folder
        // is a game's parts: asked once, and not at all in a folder that was found not to be
        // one on the way here. Such a folder may hold thousands of them.
        const bool nameless = Nup::NamelessPart(file);
        if ((nameless && nameless_asked) || taken.count(dir + "/" + file) != 0) {
            continue;
        }
        nameless_asked = nameless_asked || nameless;
        Find one;
        if (Nup::Entry(dir, file, false, one.found) > 0) {
            take(one);
        }
    }
    for (const std::string& name : folders) {
        const std::string inside = (folder == "/" ? std::string{} : folder) + "/" + name;
        if (name[0] == '.' || inside == kCovers || inside == kCache) {
            continue; // (hidden, or the menu's own pictures: no game is there)
        }
        if (IsGameFolder(inside)) {
            if (others) {
                others->push_back({inside, true});
            }
            continue;
        }
        Find one;
        const int n = Nup::Entry(dir, name, true, one.found);
        if (n > 0) {
            one.own_folder = inside;
            take(one);
        } else if (n < 0 && deeper > 0) {
            FindGames(inside, deeper - 1, true, out, taken, others);
        }
    }
}

/// A path as the C library takes it, as a path of the card.
std::string CardPath(const std::string& path) {
    return path.substr(g_root.size());
}

std::uint32_t Le32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 | static_cast<std::uint32_t>(p[2]) << 16 |
           static_cast<std::uint32_t>(p[3]) << 24;
}

std::vector<unsigned char> ReadSmall(const std::string& path, std::size_t most) {
    std::vector<unsigned char> out;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        out.resize(most);
        out.resize(std::fread(out.data(), 1, most, f));
        std::fclose(f);
    }
    return out;
}

/// The program's number in a main.npdm, or 0.
std::uint64_t NpdmId(const std::vector<unsigned char>& npdm) {
    if (npdm.size() < 0x80 || std::memcmp(npdm.data(), "META", 4) != 0) {
        return 0;
    }
    const std::uint32_t at = Le32(npdm.data() + 0x70);
    if (at + 0x18ull > npdm.size() || std::memcmp(npdm.data() + at, "ACI0", 4) != 0) {
        return 0;
    }
    return Le32(npdm.data() + at + 0x10) | static_cast<std::uint64_t>(Le32(npdm.data() + at + 0x14)) << 32;
}

/// A title id written in a file's name as "[0100ABCD12345000]", or 0.
std::uint64_t IdInName(const std::string& name) {
    for (std::size_t at = name.find('['); at != std::string::npos; at = name.find('[', at + 1)) {
        if (at + 17 < name.size() && name[at + 17] == ']') {
            const std::string hex = name.substr(at + 1, 16);
            if (hex.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
                return std::strtoull(hex.c_str(), nullptr, 16);
            }
        }
    }
    return 0;
}

/// A file's name without its ending and the tags in brackets ("Game [0100...][v0].nsp" -> "Game").
std::string PlainName(std::string name) {
    if (const std::size_t dot = name.rfind('.'); dot != std::string::npos) {
        name.resize(dot);
    }
    for (std::size_t a = name.find_first_of("[("); a != std::string::npos; a = name.find_first_of("[(")) {
        const std::size_t b = name.find_first_of("])", a);
        if (b == std::string::npos) {
            break;
        }
        name.erase(a, b - a + 1);
    }
    return Trim(name);
}

/// A game folder, as the shelf shows it: info.txt (nx2-flow's), else direct.txt (nx2-layered's), else its program and name.
Game ReadFolderGame(const std::string& card_path) {
    Game game;
    game.form = Game::Form::Folder;
    game.path = card_path;
    game.file = card_path.substr(card_path.rfind('/') + 1);
    game.own_folder = card_path;
    const Settings info = ReadSettings(card_path + "/info.txt");
    const auto get = [&](const char* key) {
        const auto it = info.find(key);
        return it == info.end() ? std::string{} : it->second;
    };
    game.title_id = std::strtoull(get("title_id").c_str(), nullptr, 16);
    game.kind = std::atoi(get("kind").c_str());
    game.title = get("title");
    game.publisher = get("publisher");
    game.version = get("version");
    game.save_size = std::strtoull(get("save").c_str(), nullptr, 10);
    game.journal_size = std::strtoull(get("journal").c_str(), nullptr, 10);
    if (const std::string a = get("aspace"); !a.empty()) {
        game.aspace = std::atoi(a.c_str());
    }
    if (!game.title_id) {
        // (nx2-layered's own folder: "<title id> <kind> <name>", then "save <size> <journal>")
        if (std::FILE* f = std::fopen(OnCard(card_path + "/direct.txt").c_str(), "rb")) {
            char line[512] = {};
            unsigned long long id = 0, save = 0, journal = 0;
            int kind = 0;
            if (std::fgets(line, sizeof line, f)) {
                char name[400] = {};
                if (std::sscanf(line, "%llx %d %399[^\r\n]", &id, &kind, name) >= 2) {
                    game.title_id = id;
                    game.kind = kind;
                    if (game.title.empty()) {
                        game.title = name;
                    }
                }
            }
            if (std::fgets(line, sizeof line, f) && std::sscanf(line, "save %llu %llu", &save, &journal) == 2) {
                game.save_size = save;
                game.journal_size = journal;
            }
            int aspace = -1;
            if (std::fgets(line, sizeof line, f) && std::sscanf(line, "aspace %d", &aspace) == 1) {
                game.aspace = aspace;
            }
            std::fclose(f);
        }
    }
    const std::vector<unsigned char> npdm = ReadSmall(OnCard(card_path + "/exefs/main.npdm"), 1 << 16);
    if (!game.title_id) {
        game.title_id = NpdmId(npdm);
    }
    // (its program's own word: a 32-bit game, whatever else was said, runs only in place of a 32-bit title)
    if (npdm.size() > 0x0C && std::memcmp(npdm.data(), "META", 4) == 0 && !(npdm[0x0C] & 1)) {
        game.kind = 4;
        game.aspace = (npdm[0x0C] >> 1) & 7;
    }
    if (game.title_id) {
        game.id = Hex16(game.title_id);
    } else {
        game.error = "its title id isn't known: it has no info.txt and no exefs/main.npdm";
    }
    if (game.kind == 0 && game.title_id) {
        // (not said: a 04 id is a native game's; a 01 one is taken as a compatibility-mode game's, which a Switch 2 Edition's
        // folder made by hand would be wrong about: its info.txt is to say kind=3)
        game.kind = (game.title_id >> 56) == 0x04 ? 2 : 1;
    }
    if (game.title.empty() || game.publisher.empty()) {
        // (its control data, when the folder has it: control.nacp, at its top or in control/)
        for (const char* nacp_at : {"/control.nacp", "/control/control.nacp"}) {
            const std::vector<unsigned char> nacp = ReadSmall(OnCard(card_path + nacp_at), 1 << 20);
            if (!nacp.empty()) {
                std::string version = game.version;
                Nup::FromNacp(nacp, game.title, game.publisher, version);
                if (game.version.empty()) {
                    game.version = version;
                }
                break;
            }
        }
    }
    if (game.title.empty()) {
        game.title = PlainName(game.file + ".x");
    }
    // its icon: icon.jpg (as unpacked here), icon.png, or the control data's own (icon_<language>.dat, a JPEG), at the folder's
    // top or in control/: for the earlier console's games as for this one's
    std::string icon_at;
    for (const std::string& dir : {card_path, card_path + "/control"}) {
        for (const char* name : {"/icon.jpg", "/icon.png", "/icon.dat", "/icon_AmericanEnglish.dat", "/icon_BritishEnglish.dat"}) {
            if (icon_at.empty() && Exists(dir + name)) {
                icon_at = dir + name;
            }
        }
        if (icon_at.empty()) {
            std::vector<std::string> files;
            ListFolders(dir, &files);
            for (const std::string& f : files) {
                if (icon_at.empty() && f.rfind("icon_", 0) == 0 && f.size() > 4 && f.substr(f.size() - 4) == ".dat") {
                    icon_at = dir + "/" + f;
                }
            }
        }
    }
    if (!game.id.empty() && !icon_at.empty() && !Exists(std::string{kCache} + "/" + game.id + ".jpg")) {
        const std::vector<unsigned char> icon = ReadSmall(OnCard(icon_at), 1 << 20);
        MakeFolders(kCache);
        if (std::FILE* out = std::fopen(OnCard(std::string{kCache} + "/" + game.id + ".jpg").c_str(), "wb")) {
            std::fwrite(icon.data(), 1, icon.size(), out);
            std::fclose(out);
        }
    }
    game.note = "Ready for LayeredFS";
    struct stat st;
    if (stat(OnCard(card_path + "/romfs.bin").c_str(), &st) == 0) {
        game.size = RomfsBytes(card_path + "/romfs.bin");
        game.mtime = st.st_mtime;
        if (S_ISDIR(st.st_mode)) {
            game.note += " (romfs.bin in parts)";
        }
    }
    return game;
}

/// An NSP file, as the shelf shows it: its title id from its ticket's name (or from its own name), its name from its file's.
/// `parts`: its parts, when it is in parts (the first is card_path).
Game ReadNspGame(const std::string& card_path, const std::vector<Nup::Part>& parts = {}) {
    Game game;
    game.form = Game::Form::Nsp;
    game.path = card_path;
    game.file = card_path.substr(card_path.rfind('/') + 1);
    if (parts.size() > 1) {
        for (const Nup::Part& part : parts) {
            game.parts.push_back({CardPath(part.path), part.size});
            game.size += part.size;
            struct stat st;
            if (stat(part.path.c_str(), &st) == 0) {
                game.mtime = std::max(game.mtime, static_cast<std::int64_t>(st.st_mtime));
            }
        }
    } else {
        game.parts.push_back({card_path, 0});
        struct stat st;
        if (stat(OnCard(card_path).c_str(), &st) == 0) {
            game.size = static_cast<std::uint64_t>(st.st_size);
            game.parts[0].size = game.size;
            game.mtime = st.st_mtime;
        }
    }
    // the PFS0's names: "<rights id>.tik", whose first 16 digits are the title's. Some dumps hold the game with its update
    // in one NSP (a ticket of each, the update's id the game's + 0x800): the game's id is the NSP's then, its update with it
    const std::vector<unsigned char> head = ReadSmall(OnCard(card_path), 0x10000);
    std::uint64_t game_id = 0, update_id = 0, other_id = 0;
    if (head.size() >= 0x104 && std::memcmp(head.data() + 0x100, "HEAD", 4) == 0) {
        // a game card's dump (XCI): which game (or games) it holds is read when it is unpacked, with the keys
        game.card_dump = true;
        game.note = "Game card dump: unpacked for LayeredFS";
    } else if (head.size() >= 16 && std::memcmp(head.data(), "PFS0", 4) == 0) {
        const std::uint32_t n = Le32(head.data() + 4), strsize = Le32(head.data() + 8);
        const std::size_t names = 16 + 24 * static_cast<std::size_t>(n);
        if (n < 1024 && names + strsize <= head.size()) {
            for (std::size_t at = names; at < names + strsize;) {
                const std::string name{reinterpret_cast<const char*>(head.data() + at)};
                if (name.size() == 36 && EndsWith(name, ".tik")) {
                    const std::uint64_t id = std::strtoull(name.substr(0, 16).c_str(), nullptr, 16);
                    std::uint64_t& slot = (id & 0xFFF) == 0 ? game_id : (id & 0xFFF) == 0x800 ? update_id : other_id;
                    if (!slot) {
                        slot = id;
                    }
                }
                at += name.size() + 1;
            }
            game.title_id = game_id ? game_id : update_id ? update_id : other_id;
            if (game_id && update_id == (game_id | 0x800)) {
                game.note = "NSP with its update: unpacked for LayeredFS";
            }
        } else {
            game.error = "it isn't an NSP file this reads";
        }
    } else {
        game.error = "it isn't an NSP file (no PFS0 header)";
    }
    if (!game.title_id) {
        game.title_id = IdInName(game.file);
    }
    if (game.title_id) {
        game.id = Hex16(game.title_id);
    }
    game.kind = 1; // (an NSP is a Switch game's: it runs in the compatibility mode)
    // (of parts, "Game [id].nsp.001": the ending of the part first)
    game.title = PlainName(parts.size() > 1 ? game.file.substr(0, game.file.rfind('.')) : game.file);
    if (parts.size() > 1) {
        game.note += " (" + std::to_string(parts.size()) + " parts)";
    }
    if (game.note.empty()) {
        game.note = "NSP: unpacked for LayeredFS";
    }
    return game;
}

} // namespace

std::uint64_t RomfsBytes(const std::string& card_path) {
    struct stat st;
    const std::string path = OnCard(card_path);
    if (stat(path.c_str(), &st) != 0) {
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        return static_cast<std::uint64_t>(st.st_size);
    }
    std::uint64_t all = 0;
    for (int k = 0; k < 64; ++k) {
        char name[8];
        std::snprintf(name, sizeof name, "/%02d", k);
        if (stat((path + name).c_str(), &st) != 0) {
            break;
        }
        all += static_cast<std::uint64_t>(st.st_size);
    }
    return all;
}

bool IsGameFolder(const std::string& card_path) {
    return (Exists(card_path + "/exefs/main") || Exists(card_path + "/exefs.nsp")) &&
           (Exists(card_path + "/romfs.bin") || IsFolder(card_path + "/romfs"));
}

namespace {

/// `title` made fit for a folder of the card: no characters the card refuses, at most 80 bytes (never half a character), no
/// dots or spaces at its ends. `ascii`: nothing but ASCII, the other characters left out.
std::string FolderName(const std::string& title, bool ascii) {
    // (punctuation that titles have and the console's card refuses in a name, though it takes most others: e.g. "–" in
    // "Kirby and the Forgotten Land – Nintendo Switch 2 Edition", "’" and "ß" too; "é", "™" or Japanese pass)
    static const struct {
        const char* from;
        const char* to;
    } kFold[] = {{"\xE2\x80\x90", "-"}, {"\xE2\x80\x91", "-"}, {"\xE2\x80\x92", "-"}, {"\xE2\x80\x93", "-"},
                 {"\xE2\x80\x94", "-"}, {"\xE2\x80\x95", "-"}, {"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"},
                 {"\xE2\x80\x9A", "'"}, {"\xE2\x80\x9C", ""},  {"\xE2\x80\x9D", ""},  {"\xE2\x80\xA6", "..."},
                 {"\xC2\xA0", " "},      {"\xC3\x9F", "ss"}};
    std::string name;
    for (std::size_t k = 0; k < title.size();) {
        std::string piece;
        bool folded = false;
        for (const auto& fold : kFold) {
            if (title.compare(k, std::strlen(fold.from), fold.from) == 0) {
                piece = fold.to;
                k += std::strlen(fold.from);
                folded = true;
                break;
            }
        }
        if (!folded) {
            // (one whole character: its lead byte and the bytes that go on with it)
            std::size_t n = 1;
            while (k + n < title.size() && (static_cast<unsigned char>(title[k + n]) & 0xC0) == 0x80) {
                ++n;
            }
            piece = title.substr(k, n);
            k += n;
            const unsigned char lead = static_cast<unsigned char>(piece[0]);
            if (lead < 0x20 || lead == 0x7F || std::strchr("\\/:*?\"<>|", piece[0]) != nullptr || (ascii && lead >= 0x80)) {
                piece.clear();
            }
        }
        if (name.size() + piece.size() <= 80) {
            name += piece;
        }
    }
    name = Trim(name);
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) {
        name.pop_back();
    }
    while (!name.empty() && (name[0] == '.' || name[0] == ' ')) {
        name.erase(0, 1);
    }
    return name;
}

/// Whether the card takes `name` for a folder in `card_folder`: one already there, or one made (and taken away again) to see.
bool CardTakes(const std::string& card_folder, const std::string& name) {
    const std::string path = OnCard(card_folder + "/" + name);
    if (Exists(card_folder + "/" + name)) {
        return true;
    }
    if (mkdir(path.c_str(), 0777) != 0) {
        return false;
    }
    rmdir(path.c_str());
    return true;
}

} // namespace

std::string FolderNameFor(const std::string& title, const std::string& fallback, const std::string& card_folder) {
    for (const bool ascii : {false, true}) {
        const std::string name = FolderName(title, ascii);
        if (!name.empty() && CardTakes(card_folder, name)) {
            return name;
        }
    }
    return fallback;
}

int CountGames(const std::string& card_path) {
    std::vector<Find> finds;
    std::set<std::string> taken;
    std::vector<Other> others;
    FindGames(card_path.empty() ? "/" : card_path, 0, false, finds, taken, &others);
    int count = static_cast<int>(others.size());
    for (const Find& find : finds) {
        // (as ScanGames has it: files that only look like parts count when they are a container)
        Nup::Info info;
        std::string error;
        count += find.found.called_nup || (Nup::Read(find.found.parts, info, error), info.container);
    }
    return count;
}

bool RemoveGame(const Game& game) {
    bool ok = true;
    for (const Game::Part& part : game.parts) {
        ok = std::remove(OnCard(part.path).c_str()) == 0 && ok;
    }
    if (ok && !game.own_folder.empty()) {
        rmdir(OnCard(game.own_folder).c_str()); // (refused when anything else is in it: then it stays)
    }
    return ok;
}

bool RemoveWithParts(const std::string& card_path) {
    std::vector<Nup::Part> parts = Nup::PartsOf(OnCard(card_path));
    if (parts.empty()) {
        return std::remove(OnCard(card_path).c_str()) == 0;
    }
    bool ok = true;
    for (const Nup::Part& part : parts) {
        ok = std::remove(part.path.c_str()) == 0 && ok;
    }
    return ok;
}

Game FolderGame(const std::string& card_path) {
    return ReadFolderGame(card_path);
}

std::vector<Game> ScanGames(const std::string& games_folder) {
    std::vector<Game> games;
    std::vector<Find> finds;
    std::set<std::string> taken;
    std::vector<Other> others;
    FindGames(games_folder, kDeepest, false, finds, taken, &others);

    // What was read before: a line for each container (name, size, time, then what it said).
    const std::string cache_path = std::string{kCache} + "/library.txt";
    std::map<std::string, std::vector<std::string>> known;
    if (std::FILE* f = std::fopen(OnCard(cache_path).c_str(), "rb")) {
        char line[2048];
        while (std::fgets(line, sizeof line, f)) {
            // (the line's end only is taken off: its last fields are empty for a game that can
            // be started, and the tabs between them are what makes them nine)
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            std::vector<std::string> fields = Split(text, '\t');
            if (fields.size() >= 9) {
                known[fields[0]] = std::move(fields);
            }
        }
        std::fclose(f);
    }

    bool changed = false;
    std::vector<std::vector<std::string>> lines;
    for (Find& find : finds) {
        Game game;
        game.path = CardPath(find.found.given);
        game.file = game.path.substr(game.path.rfind('/') + 1);
        game.own_folder = std::move(find.own_folder);
        game.size = find.found.size;
        bool there = false;
        for (const Nup::Part& part : find.found.parts) {
            game.parts.push_back({CardPath(part.path), part.size});
            struct stat st;
            if (stat(part.path.c_str(), &st) == 0) {
                there = true;
                game.mtime = std::max(game.mtime, static_cast<std::int64_t>(st.st_mtime));
            }
        }
        if (!there) {
            continue;
        }
        const std::string size_text = std::to_string(game.size), time_text = std::to_string(game.mtime);
        const auto it = known.find(game.path);
        if (it != known.end() && it->second[1] == size_text && it->second[2] == time_text) {
            const std::vector<std::string>& k = it->second;
            game.id = k[3];
            game.title_id = std::strtoull(k[3].c_str(), nullptr, 16);
            game.title = k[4];
            game.publisher = k[5];
            game.version = k[6];
            game.note = k[7];
            game.error = k[8];
        } else {
            Nup::Info info;
            std::string error;
            const bool read = Nup::Read(find.found.parts, info, error);
            if (!info.container && !find.found.called_nup) {
                // Files that look like the parts of something ("x.001", "x.002"; "0", "1" in a
                // folder) and aren't called a container's: an archive in volumes, a program's
                // own data. Only a container among those is a game.
                continue;
            }
            changed = true;
            if (read) {
                game.title_id = info.title_id;
                game.id = Hex16(info.title_id);
                game.title = Flat(info.title);
                game.publisher = Flat(info.publisher);
                game.version = Flat(info.display_version);
                if (info.updates != 0) {
                    game.note = std::to_string(info.updates) + (info.updates == 1 ? " update" : " updates");
                }
                if (info.addons != 0) {
                    game.note += (game.note.empty() ? "" : ", ") + std::to_string(info.addons) +
                                 (info.addons == 1 ? " added content" : " added contents");
                }
                if (!info.icon.empty()) {
                    MakeFolders(kCache);
                    if (std::FILE* out = std::fopen(OnCard(std::string{kCache} + "/" + game.id + ".jpg").c_str(), "wb")) {
                        std::fwrite(info.icon.data(), 1, info.icon.size(), out);
                        std::fclose(out);
                    }
                }
            } else {
                game.error = error;
            }
        }
        if (game.title.empty()) {
            // (the file's own name without ".nup"; of parts, what their names have in common, or their folder's name)
            game.title = find.found.name.empty() ? game.file : find.found.name;
        }
        lines.push_back({game.path, size_text, time_text, game.id, game.title, game.publisher, game.version, game.note, game.error});
        // (a NUP holds a native game or an enhanced edition: which, is told by its id; told for sure once it is unpacked)
        game.kind = game.title_id == 0 ? 0 : (game.title_id >> 56) == 0x04 ? 2 : 3;
        games.push_back(std::move(game));
    }
    // the game folders and the NSP files; an NSP that is an update (its id ends 800) goes with its game's, when that is here
    std::vector<Game> nsps;
    for (const Other& other : others) {
        if (other.folder) {
            games.push_back(ReadFolderGame(other.path));
        } else {
            nsps.push_back(ReadNspGame(other.path, other.parts));
        }
    }
    for (Game& nsp : nsps) {
        if ((nsp.title_id & 0xFFF) != 0x800) {
            continue;
        }
        for (Game& base : nsps) {
            if (base.title_id && base.title_id == (nsp.title_id & ~0xFFFull) && (base.update.empty() || base.update < nsp.path)) {
                base.update = nsp.path; // (the last by name, of several: the newest, as such files are named)
                nsp.title_id = 0;       // (taken: not listed by itself)
            }
        }
    }
    // nx2-layered's game folders (/nx2/<name>/: exefs/ and romfs.bin, direct.txt), read where they are
    if (games_folder != "/nx2") {
        for (const std::string& name : ListFolders("/nx2")) {
            const std::string at = "/nx2/" + name;
            if (name[0] != '.' && IsGameFolder(at)) {
                games.push_back(ReadFolderGame(at));
            }
        }
    }
    for (Game& nsp : nsps) {
        if (!nsp.update.empty()) {
            nsp.note = "NSP and its update: unpacked for LayeredFS";
        }
        if ((nsp.title_id & 0xFFF) == 0x800) {
            nsp.error = "it is an update: put its game's NSP beside it";
        }
        if (nsp.title_id != 0 || !nsp.error.empty() || nsp.id.empty()) {
            if (nsp.id.empty() && nsp.error.empty() && nsp.note.rfind("NSP", 0) == 0) {
                nsp.note = "NSP: unpacked for LayeredFS (its title id is told then)";
            }
            games.push_back(std::move(nsp));
        }
    }
    if (changed || lines.size() != known.size()) {
        MakeFolders(kCache);
        if (std::FILE* f = std::fopen(OnCard(cache_path).c_str(), "wb")) {
            for (const auto& fields : lines) {
                for (std::size_t k = 0; k < fields.size(); ++k) {
                    std::fprintf(f, "%s%s", k ? "\t" : "", Flat(fields[k]).c_str());
                }
                std::fputc('\n', f);
            }
            std::fclose(f);
        }
    }
    // One entry for one game: a NUP, NSP or game card's dump of a game whose folder is here already goes with the folder
    // (the first of them, when there are several), to be deleted when the user says so.
    for (Game& folder : games) {
        if (folder.form != Game::Form::Folder || !folder.title_id) {
            continue;
        }
        for (Game& other : games) {
            if (other.form != Game::Form::Folder && other.title_id && other.error.empty() &&
                (other.title_id & ~0xFFFull) == (folder.title_id & ~0xFFFull)) {
                folder.dups.push_back(other);
                other.title_id = ~0ull; // (taken: dropped below)
            }
        }
        if (!folder.dups.empty()) {
            std::uint64_t size = 0;
            for (const Game& d : folder.dups) {
                size += d.size;
            }
            folder.note += "; also as " + std::string{folder.dups[0].form == Game::Form::Nup ? "a NUP file" : "an NSP file"} + " (" +
                           HumanSize(size) + ")";
        }
    }
    games.erase(std::remove_if(games.begin(), games.end(), [](const Game& g) { return g.title_id == ~0ull; }), games.end());
    std::sort(games.begin(), games.end(), [](const Game& a, const Game& b) {
        const std::string x = Lower(a.title), y = Lower(b.title);
        return x != y ? x < y : a.file < b.file;
    });
    return games;
}

std::uint32_t FolderColorOf(const std::string& said) {
    if (said.size() == 7 && said[0] == '#') {
        return static_cast<std::uint32_t>(std::strtoul(said.c_str() + 1, nullptr, 16));
    }
    for (const FolderColor& fc : kFolderColors) {
        if (Lower(said) == Lower(fc.name)) {
            return fc.rgb;
        }
    }
    return kFolderColors[0].rgb;
}

namespace {

/// How much of a pixel (x, y, its middle at +0.5) a rounded rectangle covers: four samples.
float Cover(float x, float y, float x0, float y0, float x1, float y1, float r) {
    int in = 0;
    for (const float dy : {0.25f, 0.75f}) {
        for (const float dx : {0.25f, 0.75f}) {
            const float px = x + dx, py = y + dy;
            if (px < x0 || px > x1 || py < y0 || py > y1) {
                continue;
            }
            const float cx = px < x0 + r ? x0 + r - px : px > x1 - r ? px - (x1 - r) : 0.0f;
            const float cy = py < y0 + r ? y0 + r - py : py > y1 - r ? py - (y1 - r) : 0.0f;
            in += cx * cx + cy * cy <= r * r ? 1 : 0;
        }
    }
    return in / 4.0f;
}

/// A folder of a colour, drawn on a soft tile of the same colour: the picture of a folder that has none of its own.
void FolderPicture(std::uint32_t rgb, std::vector<SwitchFrontend::Ui::u32>& px, int size) {
    const float R = static_cast<float>((rgb >> 16) & 0xFF), G = static_cast<float>((rgb >> 8) & 0xFF), B = static_cast<float>(rgb & 0xFF);
    px.assign(static_cast<std::size_t>(size) * size, 0);
    const float s = size / 256.0f;
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            // the tile: the colour, very light, a little darker downwards
            const float t = fy / size;
            float r = mix(255.0f, R, 0.16f + 0.08f * t), g = mix(255.0f, G, 0.16f + 0.08f * t), b = mix(255.0f, B, 0.16f + 0.08f * t);
            const auto over = [&](float cover, float cr, float cg, float cb) {
                r = mix(r, cr, cover), g = mix(g, cg, cover), b = mix(b, cb, cover);
            };
            // its shadow, the back with its tab, a sheet of paper, the front
            over(0.25f * Cover(fx, fy, 40 * s, 80 * s, 222 * s, 214 * s, 16 * s), R * 0.35f, G * 0.35f, B * 0.35f);
            const float back = 0.78f;
            over(Cover(fx, fy, 34 * s, 56 * s, 112 * s, 92 * s, 10 * s), R * back, G * back, B * back);
            over(Cover(fx, fy, 34 * s, 70 * s, 222 * s, 204 * s, 14 * s), R * back, G * back, B * back);
            over(Cover(fx, fy, 50 * s, 80 * s, 206 * s, 170 * s, 6 * s), 250, 250, 246);
            const float lift = 0.12f * (1.0f - std::min(1.0f, std::max(0.0f, (fy - 96 * s) / (110 * s))));
            over(Cover(fx, fy, 26 * s, 96 * s, 230 * s, 208 * s, 14 * s), mix(R, 255, lift), mix(G, 255, lift), mix(B, 255, lift));
            over(0.55f * Cover(fx, fy, 34 * s, 100 * s, 222 * s, 104 * s, 2 * s), mix(R, 255, 0.5f), mix(G, 255, 0.5f), mix(B, 255, 0.5f));
            px[static_cast<std::size_t>(y) * size + x] = SwitchFrontend::Ui::MakeColor(static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                                                                                       static_cast<std::uint8_t>(b));
        }
    }
}

} // namespace

std::string FolderIconName(const std::string& folder) {
    std::string name = folder;
    for (char& ch : name) {
        if (std::strchr("/\\:*?\"<>|", ch) != nullptr) {
            ch = '_';
        }
    }
    return name;
}

void LoadIcon(Game& game, int& budget) {
    if (game.icon_tried || budget <= 0 || (game.id.empty() && game.form != Game::Form::Homebrew && game.form != Game::Form::Group)) {
        return;
    }
    game.icon_tried = true;
    --budget;
    SwitchFrontend::Ui::Image image;
    if (game.form == Game::Form::Group) {
        // (a folder's own picture, when one was put for it: /nx2-flow/folders/<its name>.png or .jpg, square)
        const std::string base = std::string{kFolderIcons} + "/" + FolderIconName(game.title);
        for (const char* ext : {".png", ".jpg"}) {
            if (Images::LoadFile(OnCard(base + ext), image, 256) && image.w == image.h && image.w > 0) {
                game.icon_size = image.w;
                game.icon = std::move(image.px);
                return;
            }
        }
        // (none: a folder, drawn, of its colour)
        ++budget;
        FolderPicture(game.tint, game.icon, 128);
        game.icon_size = 128;
        return;
    }
    if (game.form == Game::Form::Homebrew) {
        // (its icon, a JPEG in its NRO's assets)
        if (game.icon_bytes == 0 || game.icon_bytes > (4u << 20)) {
            return;
        }
        std::vector<std::uint8_t> jpeg(static_cast<std::size_t>(game.icon_bytes));
        if (std::FILE* f = std::fopen(OnCard(game.path).c_str(), "rb")) {
            const bool ok = std::fseek(f, static_cast<long>(game.icon_at), SEEK_SET) == 0 && std::fread(jpeg.data(), 1, jpeg.size(), f) == jpeg.size();
            std::fclose(f);
            if (ok && Images::LoadMemory(jpeg.data(), jpeg.size(), image, 256)) {
                game.icon_size = image.w;
                game.icon = std::move(image.px);
            }
        }
        return;
    }
    if (Images::LoadFile(OnCard(std::string{kCache} + "/" + game.id + ".jpg"), image, 256) && image.w == image.h) {
        game.icon_size = image.w;
        game.icon = std::move(image.px);
    }
}

namespace {

/// One NRO's title, author, version and where its icon is (its assets: "ASET" after the program, nro's size at 0x18).
bool ReadNro(const std::string& card_path, Game& out) {
    std::FILE* f = std::fopen(OnCard(card_path).c_str(), "rb");
    if (!f) {
        return false;
    }
    std::uint8_t head[0x80] = {};
    bool ok = std::fread(head, 1, sizeof head, f) == sizeof head && std::memcmp(head + 0x10, "NRO0", 4) == 0;
    if (ok) {
        std::uint32_t size = 0;
        std::memcpy(&size, head + 0x18, 4);
        std::uint8_t aset[0x38] = {};
        if (std::fseek(f, static_cast<long>(size), SEEK_SET) == 0 && std::fread(aset, 1, sizeof aset, f) == sizeof aset &&
            std::memcmp(aset, "ASET", 4) == 0) {
            std::uint64_t icon_off = 0, icon_size = 0, nacp_off = 0, nacp_size = 0;
            std::memcpy(&icon_off, aset + 0x08, 8), std::memcpy(&icon_size, aset + 0x10, 8);
            std::memcpy(&nacp_off, aset + 0x18, 8), std::memcpy(&nacp_size, aset + 0x20, 8);
            out.icon_at = size + icon_off;
            out.icon_bytes = icon_size;
            if (nacp_size >= 0x4000 && nacp_size < (1u << 20)) {
                std::vector<std::uint8_t> nacp(static_cast<std::size_t>(nacp_size));
                if (std::fseek(f, static_cast<long>(size + nacp_off), SEEK_SET) == 0 && std::fread(nacp.data(), 1, nacp.size(), f) == nacp.size()) {
                    Nup::FromNacp(nacp, out.title, out.publisher, out.version);
                }
            }
        }
    }
    std::fclose(f);
    return ok;
}

} // namespace

std::vector<Game> ScanHomebrew() {
    std::vector<Game> out;
    const auto add = [&](const std::string& path, const std::string& name) {
        if (name.size() < 5 || Lower(name.substr(name.size() - 4)) != ".nro") {
            return;
        }
        // (the game loader, which needs a game to be given it, and this menu)
        if (path == kGameNro || path == kMenuNro || Lower(name) == "nx2-game.nro") {
            return;
        }
        Game g;
        g.form = Game::Form::Homebrew;
        g.path = path;
        g.file = name;
        if (!ReadNro(path, g)) {
            return;
        }
        if (g.title.empty()) {
            g.title = name.substr(0, name.size() - 4);
        }
        struct stat st {};
        if (stat(OnCard(path).c_str(), &st) == 0) {
            g.size = static_cast<std::uint64_t>(st.st_size);
        }
        out.push_back(std::move(g));
    };
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders("/switch", &files);
    for (const std::string& f : files) {
        add("/switch/" + f, f);
    }
    for (const std::string& d : folders) {
        std::vector<std::string> inner;
        ListFolders("/switch/" + d, &inner);
        for (const std::string& f : inner) {
            add("/switch/" + d + "/" + f, f);
        }
    }
    std::sort(out.begin(), out.end(), [](const Game& a, const Game& b) { return Lower(a.title) < Lower(b.title); });
    return out;
}

std::vector<std::string> ModSets(const Game& game) {
    return ListFolders(game.Folder() + "/modsets");
}

std::vector<std::string> SaveSlots(const Game& game) {
    return ListFolders(game.Folder() + "/saves");
}

std::string SlotFolder(const Game& game, const std::string& slot) {
    return slot.empty() || slot == "default" ? game.Folder() + "/save" : game.Folder() + "/saves/" + slot;
}

std::string CleanSlotName(const std::string& typed) {
    std::string name;
    for (const char ch : typed) {
        const bool fine = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-' ||
                          ch == '_' || ch == '.';
        if (!fine || name.size() >= 32 || (ch == ' ' && !name.empty() && name.back() == ' ')) {
            continue; // (what is left out may leave two spaces together: one is kept)
        }
        name += ch;
    }
    // (a folder's name neither begins nor ends with a space or a dot on this kind of card)
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) {
        name.pop_back();
    }
    std::size_t first = 0;
    while (first < name.size() && (name[first] == ' ' || name[first] == '.')) {
        ++first;
    }
    name = name.substr(first);
    return Lower(name) == "default" ? std::string{} : name;
}

namespace {

bool CopyFileAtomic(const std::string& src_path, const std::string& dst_path,
                    const std::string& name, std::vector<char>& block, std::string& error) {
    std::FILE* in = std::fopen(src_path.c_str(), "rb");
    if (!in) {
        error = name + " couldn't be read";
        return false;
    }
    const std::string tmp_path = dst_path + ".tmp";
    std::FILE* out = std::fopen(tmp_path.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        error = name + " couldn't be written";
        return false;
    }
    bool ok = true;
    for (;;) {
        const std::size_t got = std::fread(block.data(), 1, block.size(), in);
        if (got == 0) {
            ok = std::ferror(in) == 0;
            break;
        }
        if (std::fwrite(block.data(), 1, got, out) != got) {
            ok = false;
            break;
        }
    }
    std::fclose(in);
    if (ok && (std::fflush(out) != 0 || std::ferror(out) != 0)) {
        ok = false;
    }
    if (std::fclose(out) != 0) {
        ok = false;
    }
    if (!ok) {
        std::remove(tmp_path.c_str());
        error = name + " couldn't be copied (is the card full?)";
        return false;
    }
    if (std::rename(tmp_path.c_str(), dst_path.c_str()) != 0) {
        const int err = errno;
        bool renamed = false, removed = false;
        // Horizon OS (fsFsRenameFile) and Windows refuse rename() onto an existing file.
        if (err == EEXIST
#ifdef _WIN32
            || err == EACCES
#endif
        ) {
            if (std::remove(dst_path.c_str()) == 0) {
                removed = true;
                renamed = std::rename(tmp_path.c_str(), dst_path.c_str()) == 0;
            }
        }
        if (!renamed) {
            // (With the old file already gone, the whole new copy is all there is of it: kept, under its ".tmp" name.)
            if (!removed) {
                std::remove(tmp_path.c_str());
            }
            error = removed ? name + " was copied but couldn't be given its name: it is kept as " + name + ".tmp"
                            : name + " couldn't be copied (is the card full?)";
            return false;
        }
    }
    return true;
}

} // namespace

bool CopyFolder(const std::string& from_card_path, const std::string& to_card_path, std::string& error) {
    MakeFolders(to_card_path);
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(from_card_path, &files);
    std::vector<char> block(1 << 20);
    for (const std::string& name : files) {
        if (!CopyFileAtomic(OnCard(from_card_path + "/" + name), OnCard(to_card_path + "/" + name),
                            name, block, error)) {
            return false;
        }
    }
    for (const std::string& name : folders) {
        if (!CopyFolder(from_card_path + "/" + name, to_card_path + "/" + name, error)) {
            return false;
        }
    }
    return true;
}

bool RemoveFolder(const std::string& card_path) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(card_path, &files);
    bool ok = true;
    for (const std::string& name : files) {
        ok = std::remove(OnCard(card_path + "/" + name).c_str()) == 0 && ok;
    }
    for (const std::string& name : folders) {
        ok = RemoveFolder(card_path + "/" + name) && ok;
    }
    return rmdir(OnCard(card_path).c_str()) == 0 && ok;
}

} // namespace Flow

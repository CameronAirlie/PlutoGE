#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentText.h"
#include "PlutoGE/platform/ContentPatching.h"
#include "PlutoGE/platform/ContentCipher.h"
#include <chrono>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
using namespace PlutoGE::content;
void Require(bool value, const std::string &message) { if (!value) throw std::runtime_error(message); }
void Write(const fs::path &path, const std::string &data)
{
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary); out.write(data.data(), data.size());
    Require(bool(out), "Fixture write");
}
template<class T> void Put(std::ostream &out, T value)
{ for (unsigned i = 0; i < sizeof(T); ++i) out.put(static_cast<char>(value >> (8 * i))); }
void Legacy(const fs::path &path, std::string name, std::string bytes)
{
    std::ofstream out(path, std::ios::binary); out.write("PLUTOPK1", 8);
    Put(out, std::uint32_t{1}); Put(out, std::uint32_t{1}); Put(out, static_cast<std::uint32_t>(name.size())); Put(out, static_cast<std::uint64_t>(bytes.size()));
    for (auto &c : name) c ^= 0xA7; for (auto &c : bytes) c ^= 0xA7;
    out << name << bytes;
}

// A format 2 pack, written as the previous writer did: one raw block per file, a CRC'd index.
std::uint32_t Crc32(std::string_view bytes)
{
    std::uint32_t crc = 0xffffffffu;
    for (unsigned char c : bytes) { crc ^= c; for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u))); }
    return ~crc;
}
void Version2(const fs::path &path, const std::string &name, const std::string &bytes)
{
    std::ostringstream index(std::ios::binary);
    Put(index, static_cast<std::uint32_t>(name.size())); index << name; Put(index, static_cast<std::uint64_t>(bytes.size()));
    Put(index, std::uint32_t{1}); Put(index, std::uint64_t{40}); Put(index, static_cast<std::uint32_t>(bytes.size()));
    Put(index, static_cast<std::uint32_t>(bytes.size())); Put(index, Crc32(bytes)); Put(index, std::uint32_t{0});
    const auto indexBytes = index.str();
    std::ofstream out(path, std::ios::binary); out.write("PLUTOPK2", 8);
    Put(out, std::uint32_t{2}); Put(out, std::uint32_t{256 * 1024}); Put(out, std::uint64_t{40 + bytes.size()});
    Put(out, static_cast<std::uint64_t>(indexBytes.size())); Put(out, Crc32(indexBytes)); Put(out, std::uint32_t{1});
    out << bytes << indexBytes;
}

// Format 3: deduplication, metadata, packs without names, deletions, stable layouts and alignment.
void Version3(const fs::path &root)
{
    std::string error;
    std::mt19937 rng(7);
    const auto noise = [&](std::size_t size) { std::string text(size, '\0'); for (auto &c : text) c = static_cast<char>(rng()); return text; };
    const auto a = noise(300000), b = noise(5000), c = std::string(400000, 'c');
    const auto source = root / "v3/source";
    Write(source / "Assets/a.bin", a);
    Write(source / "Assets/copy-of-a.bin", a);
    Write(source / "Assets/b.bin", b);
    Write(source / "Assets/c.txt", c);

    // Identical files share one payload; metadata round-trips.
    PackWriteStatistics statistics;
    PackOptions options;
    options.contentVersion = 7;
    options.group = "base";
    Require(WritePack(source, root / "v3/base.plutopack", options, &error, &statistics), error);
    Require(statistics.duplicateFiles == 1, "Identical files were stored twice");
    auto base = Pack::Open(root / "v3/base.plutopack", &error);
    Require(base && base->Verify(&error), error);
    Require(base->Metadata().formatVersion == 3 && base->Metadata().contentVersion == 7 && base->Metadata().group == "base" &&
                base->Metadata().hasNameTable, "Pack metadata did not round-trip");
    std::string bytes(a.size(), '\0');
    Require(base->Read("Assets/copy-of-a.bin", 0, bytes, &error) && bytes == a, "A deduplicated file reads its content");
    Require(fs::file_size(root / "v3/base.plutopack") < a.size() + b.size() + 20000, "The duplicate was stored");
    Require(base->Contains("ASSETS/B.BIN") && base->Size("assets/b.bin") == b.size(), "Lookups ignore case");

    // Without a name table: lookups work, listing does not.
    options.nameTable = false;
    Require(WritePack(source, root / "v3/nameless.plutopack", options, &error), error);
    auto nameless = Pack::Open(root / "v3/nameless.plutopack", &error);
    Require(nameless && nameless->Files().empty() && nameless->Contains("Assets/c.txt") && !nameless->Metadata().hasNameTable,
            "A pack without names still finds files by path");
    bytes.resize(c.size());
    Require(nameless->Read("Assets/c.txt", 0, bytes, &error) && bytes == c, "A pack without names reads files");
    {
        std::ifstream in(root / "v3/nameless.plutopack", std::ios::binary);
        const std::string all((std::istreambuf_iterator<char>(in)), {});
        Require(all.find("copy-of-a") == std::string::npos, "A pack without names stores no paths");
    }

    // A patch: replaces one file, adds one, deletes one; mounted over the base.
    const auto patchSource = root / "v3/patch";
    Write(patchSource / "Assets/b.bin", "patched b");
    Write(patchSource / "Assets/new.txt", "new");
    PackOptions patch;
    patch.contentVersion = 8;
    patch.baseVersion = 7;
    patch.deletedPaths = {"Assets/c.txt"};
    Require(WritePack(patchSource, root / "v3/patch.plutopack", patch, &error), error);
    auto patchPack = Pack::Open(root / "v3/patch.plutopack", &error);
    Require(patchPack && patchPack->Deletes("assets/c.txt") && !patchPack->Contains("Assets/c.txt") && patchPack->Metadata().baseVersion == 7,
            "A patch records its deletions and base version");
    const auto mount = root / "v3/mounted";
    Require(Mount(root / "v3/base.plutopack", mount, &error) && Mount(root / "v3/patch.plutopack", mount, &error), error);
    Require(ReadFile(mount / "Assets/b.bin", bytes, &error) && bytes == "patched b", "The patch replaces a file");
    Require(ReadFile(mount / "Assets/a.bin", bytes, &error) && bytes == a, "Files the patch leaves alone read from the base");
    Require(!Exists(mount / "Assets/c.txt") && !ReadFile(mount / "Assets/c.txt", bytes), "A deleted file is gone");
    Require(Exists(mount / "Assets/new.txt"), "The patch adds a file");
    Require(Files(mount).size() == 4, "Listing applies the patch's additions and deletions");
    UnmountAll();
    Require(!WritePack(patchSource, root / "v3/bad.plutopack", PackOptions{.deletedPaths = {"Assets/b.bin"}}, &error),
            "A pack cannot both hold and delete a path");

    // Stable layout: unchanged payloads keep their offsets when another grows; new data goes after them.
    PackOptions stable;
    stable.stableLayout = true;
    stable.alignment = 4096;
    const auto stablePack = root / "v3/stable.plutopack";
    Require(WritePack(source, stablePack, stable, &error), error);
    std::string before;
    Require(ReadFile(stablePack, before, &error), error);
    Require(Pack::Open(stablePack)->Verify(&error), error);
    Write(source / "Assets/b.bin", b + "grown");
    fs::remove(source / "Assets/copy-of-a.bin");
    Require(WritePack(source, stablePack, stable, &error, &statistics), error);
    std::string after;
    Require(ReadFile(stablePack, after, &error), error);
    auto stableRead = Pack::Open(stablePack, &error);
    Require(stableRead && stableRead->Verify(&error), error);
    bytes.resize(b.size() + 5);
    Require(stableRead->Read("Assets/b.bin", 0, bytes, &error) && bytes == b + "grown", "A changed file reads its new content");
    Require(statistics.keptPayloads == 2, "Unchanged payloads were not kept in place");
    // a.bin and c.txt kept their offsets, so the bytes where they were are unchanged (b.bin's old place is a gap).
    std::size_t unchanged = 0;
    for (std::size_t i = 4096; i < std::min(before.size(), after.size()) - 64; ++i) if (before[i] == after[i]) ++unchanged;
    Require(unchanged > a.size(), "Kept payloads moved");
    // Removing most content compacts the file instead of keeping large gaps.
    fs::remove(source / "Assets/a.bin");
    fs::remove(source / "Assets/c.txt");
    Require(WritePack(source, stablePack, stable, &error, &statistics), error);
    Require(statistics.keptPayloads == 0 && fs::file_size(stablePack) < 4096 * 4, "A mostly empty layout was not compacted");

    // Format 2 packs still read.
    Version2(root / "v3/version2.plutopack", "Assets/old.txt", "format two");
    auto version2 = Pack::Open(root / "v3/version2.plutopack", &error);
    bytes.resize(10);
    Require(version2 && version2->Verify(&error) && version2->Read("Assets/old.txt", 0, bytes, &error) && bytes == "format two" &&
                version2->Metadata().formatVersion == 2, "Format 2 packs no longer read: " + error);
}

// Binary text (ContentText.h): exact round trips, damage, and transparent reads through the content layer.
void BinaryText(const fs::path &root)
{
    std::string error;
    const std::string scene = "SCENE\t1\nENTITY\t1063\t0\t1\tBall Marker\t0.000000,0.020000,0.000000\r\n"
                              "PROPERTY\tVisible\t4\ttrue\t0\nPROPERTY\tVisible\t4\ttrue\t0\nColor=0.055,0.19,0.12,1\n";
    for (const std::string &text : {scene, std::string(), std::string("\t\t\n\n,,"), std::string("Name=\xc3\xa9\xe6\x97\xa5"),
                                    std::string(100000, 'x'), std::string("trailing separator ")})
    {
        const auto encoded = EncodeBinaryText(text);
        Require(IsBinaryText(encoded), "Encoded text is not marked");
        const auto decoded = DecodeBinaryText(encoded);
        Require(decoded && *decoded == text, "Binary text did not round-trip");
    }
    const auto encoded = EncodeBinaryText(scene);
    Require(encoded.find("PROPERTY\tVisible") == std::string::npos, "Encoded text still reads as text");
    for (std::size_t cut : {std::size_t(9), encoded.size() / 2, encoded.size() - 1})
        Require(!DecodeBinaryText(encoded.substr(0, cut)), "Truncated binary text decoded");
    auto damaged = encoded;
    damaged.back() = static_cast<char>(0x7f);
    Require(!DecodeBinaryText(damaged) || *DecodeBinaryText(damaged) != scene, "Damaged binary text decoded as the original");

    // Through the content layer, loose and packed: readers see the text.
    const auto source = root / "binary-text/source";
    Write(source / "Assets/Main.plutoscene", encoded);
    Write(source / "Assets/Plain.plutomaterial", "Color=1,1,1,1\n");
    std::string bytes;
    Require(ReadFile(source / "Assets/Main.plutoscene", bytes, &error) && bytes == scene, "A loose binary text file did not decode");
    {
        InputFile input(source / "Assets/Main.plutoscene", std::ios::binary);
        const std::string streamed((std::istreambuf_iterator<char>(input)), {});
        Require(input.is_open() && streamed == scene, "A loose binary text stream did not decode");
    }
    Require(WritePack(source, root / "binary-text.plutopack", {}, &error), error);
    const auto mount = root / "binary-text/mounted";
    Require(Mount(root / "binary-text.plutopack", mount, &error), error);
    Require(ReadFile(mount / "Assets/Main.plutoscene", bytes, &error) && bytes == scene, "A packed binary text file did not decode");
    // Sizes are what readers get: code that sizes a buffer before reading must see the text's length.
    std::error_code sizeError;
    Require(FileSize(mount / "Assets/Main.plutoscene", sizeError) == scene.size() &&
                FileSize(source / "Assets/Main.plutoscene", sizeError) == scene.size() &&
                FileSize(mount / "Assets/Plain.plutomaterial", sizeError) == 14,
            "Binary text reports its stored size");
    InputFile text(mount / "Assets/Main.plutoscene");
    std::string line, last;
    while (std::getline(text, line)) last = line;
    Require(last == "Color=0.055,0.19,0.12,1", "Text-mode reads of binary text lost lines");
    Require(ReadFile(mount / "Assets/Plain.plutomaterial", bytes, &error) && bytes == "Color=1,1,1,1\n", "Plain text changed");
    UnmountAll();
}

// Patches and content groups (ContentPatching.h): generated from two builds, discovered beside the game, version-checked.
void Patching(const fs::path &root)
{
    std::string error;
    const auto game = root / "patching/game";
    const auto v1 = root / "patching/v1", v2 = root / "patching/v2", v3 = root / "patching/v3";
    Write(v1 / "Assets/kept.txt", "kept");
    Write(v1 / "Assets/changed.txt", "old");
    Write(v1 / "Assets/removed.txt", "gone soon");
    fs::create_directories(v2);
    fs::copy(v1, v2, fs::copy_options::recursive);
    Write(v2 / "Assets/changed.txt", "new");
    Write(v2 / "Assets/added.txt", "added");
    fs::remove(v2 / "Assets/removed.txt");
    fs::create_directories(v3);
    fs::copy(v2, v3, fs::copy_options::recursive);
    Write(v3 / "Assets/kept.txt", "kept, then changed in v3");

    PackOptions options;
    options.contentVersion = 1;
    Require(WritePack(v1, game / "Game.plutopack", options, &error), error);
    options.contentVersion = 2;
    Require(WritePack(v2, root / "patching/Game-v2.plutopack", options, &error), error);
    options.contentVersion = 3;
    Require(WritePack(v3, root / "patching/Game-v3.plutopack", options, &error), error);

    // Build 1 -> 2 and 2 -> 3 patches; installed beside build 1's pack they bring it to build 3.
    PatchStatistics statistics;
    Require(WritePatchPack(game / "Game.plutopack", root / "patching/Game-v2.plutopack", game / "Game_P1.plutopack", {}, &error, &statistics), error);
    Require(statistics.added == 1 && statistics.changed == 1 && statistics.removed == 1 && statistics.unchanged == 1,
            "The patch did not hold exactly what changed");
    auto patch = Pack::Open(game / "Game_P1.plutopack", &error);
    Require(patch && patch->Metadata().baseVersion == 1 && patch->Metadata().contentVersion == 2 && !patch->Contains("Assets/kept.txt") &&
                patch->Deletes("Assets/removed.txt"), "The patch records versions, changes and deletions");
    Require(WritePatchPack(root / "patching/Game-v2.plutopack", root / "patching/Game-v3.plutopack", game / "Game_P2.plutopack", {}, &error), error);
    Write(root / "patching/dlc/Assets/DLC/level.txt", "dlc");
    PackOptions dlc;
    dlc.group = "forest";
    Require(WritePack(root / "patching/dlc", game / "Game-forest.plutopack", dlc, &error), error);

    GameContentPacks packs;
    Require(DiscoverGameContent(game / "Game.plutopack", packs, &error), error);
    Require(packs.patches.size() == 2 && packs.patches[0].filename() == "Game_P1.plutopack" && packs.groups.size() == 1,
            "Patches and groups beside the game were not discovered in order");
    const auto mount = root / "patching/mounted";
    Require(MountGameContent(packs, mount, &error), error);
    std::string bytes;
    Require(ReadFile(mount / "Assets/changed.txt", bytes) && bytes == "new", "Patch 1 did not apply");
    Require(ReadFile(mount / "Assets/kept.txt", bytes) && bytes == "kept, then changed in v3", "Patch 2 did not apply");
    Require(!Exists(mount / "Assets/removed.txt") && Exists(mount / "Assets/added.txt"), "Additions and deletions did not apply");
    Require(ReadFile(mount / "Assets/DLC/level.txt", bytes) && bytes == "dlc", "The content group was not mounted");
    UnmountAll();

    // A patch for another build fails, naming both versions.
    fs::remove(game / "Game_P1.plutopack");
    Require(DiscoverGameContent(game / "Game.plutopack", packs, &error) && !MountGameContent(packs, mount, &error) &&
                error.find("applies to content version 2") != std::string::npos &&
                error.find("version 1") != std::string::npos, "A patch for another version mounted: " + error);
    UnmountAll();
}

// Encryption (ContentCipher.h): the cipher against RFC 8439, and encrypted packs.
void Encryption(const fs::path &root)
{
    // RFC 8439 section 2.4.2: key 00..1f, nonce 00 00 00 00 00 00 00 4a 00 00 00 00, initial counter 1.
    PackKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(i);
    const std::array<std::uint8_t, 12> nonce{0, 0, 0, 0, 0, 0, 0, 0x4a, 0, 0, 0, 0};
    std::string text = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    const auto plain = text;
    ChaCha20Xor(key, nonce, 1, text);
    const unsigned char expected[] = {0x6e, 0x2e, 0x35, 0x9a, 0x25, 0x68, 0xf9, 0x80, 0x41, 0xba, 0x07, 0x28, 0xdd, 0x0d, 0x69, 0x81};
    Require(std::equal(std::begin(expected), std::end(expected), reinterpret_cast<const unsigned char *>(text.data())),
            "ChaCha20 does not match RFC 8439");
    Require(static_cast<unsigned char>(text[text.size() - 2]) == 0x87 && static_cast<unsigned char>(text.back()) == 0x4d,
            "ChaCha20 key stream drifts past the first block");
    ChaCha20Xor(key, nonce, 1, text);
    Require(text == plain, "ChaCha20 does not decrypt its own output");
    Require(PackKeyFromHex(PackKeyToHex(key)) == key && !PackKeyFromHex("00") && GeneratePackKey() != GeneratePackKey(),
            "Pack keys do not round-trip through hex");

    std::string error;
    const auto source = root / "encrypted/source";
    const std::string secret = "SECRET MATERIAL TEXT " + std::string(300000, 's');
    Write(source / "Assets/secret.txt", secret);
    Write(source / "Assets/other.bin", std::string(5000, 'o'));
    ClearPackKeys();
    PackOptions options;
    options.encryptionKey = GeneratePackKey();
    options.stableLayout = true;
    options.alignment = 4096;
    const auto packPath = root / "encrypted/Game.plutopack";
    Require(WritePack(source, packPath, options, &error), error);
    ClearPackKeys();
    Require(!Pack::Open(packPath, &error) && error.find("encrypted") != std::string::npos, "An encrypted pack opened without its key");
    std::string stored;
    Require(ReadFile(packPath, stored, &error), error);
    Require(stored.find("secret.txt") == std::string::npos && stored.find("SECRET MATERIAL") == std::string::npos,
            "An encrypted pack shows its names or content");
    RegisterPackKey(*options.encryptionKey);
    auto pack = Pack::Open(packPath, &error);
    Require(pack && pack->Metadata().encrypted && pack->Verify(&error), "An encrypted pack does not open with its key: " + error);
    std::string bytes(secret.size(), '\0');
    Require(pack->Read("Assets/secret.txt", 0, bytes, &error) && bytes == secret, "Encrypted content does not read back");
    pack.reset();

    // Unchanged content with the same key and a stable layout writes the same bytes: store updates stay empty.
    Require(WritePack(source, packPath, options, &error), error);
    std::string again;
    Require(ReadFile(packPath, again, &error) && again == stored, "An unchanged encrypted rebuild changed bytes");
    // A new key: the previous pack is read with its own key and everything is written with the new one.
    const auto oldKey = *options.encryptionKey;
    options.encryptionKey = GeneratePackKey();
    Require(WritePack(source, packPath, options, &error), error);
    ClearPackKeys();
    RegisterPackKey(*options.encryptionKey);
    pack = Pack::Open(packPath, &error);
    Require(pack && pack->Read("Assets/secret.txt", 0, bytes, &error) && bytes == secret, "A re-keyed pack does not read: " + error);
    pack.reset();
    ClearPackKeys();
    RegisterPackKey(oldKey);
    Require(!Pack::Open(packPath), "The old key opened a re-keyed pack");
    ClearPackKeys();
}
int main(int argc, char **argv)
{
    auto root = fs::temp_directory_path() / ("pluto-pack-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { UnmountAll(); std::error_code ec; fs::remove_all(root, ec); } } cleanup{root};
    try
    {
        const auto source = root / "source", packed = root / "game.plutopack", mount = root / "virtual";
        const std::string large(700000, 'x');
        std::string random(600000, '\0'); std::mt19937 rng(42); for (auto &c : random) c = static_cast<char>(rng());
        Write(source / "Assets/large.bin", large); Write(source / "Assets/random.bin", random);
        Write(source / "Assets/empty", ""); Write(source / "game.plutoproject", "one\r\ntwo\r\n");
        std::string error;
        InputFile absent(""); Require(!absent && !IsMounted(""), "Empty optional asset path must fail without throwing");
        Require(WritePack(source, packed, {}, &error), error);
        Require(fs::file_size(packed) < large.size() + random.size() / 2, "Compression did not save space");
        auto pack = Pack::Open(packed, &error); Require(bool(pack), error); Require(pack->Verify(&error), error);
        std::string range(100, '\0');
        Require(pack->Read("Assets/random.bin", 262130, range, &error), error);
        Require(range == random.substr(262130, range.size()), "Cross-block random access");
        Require(!pack->Read("Assets/random.bin", random.size() - 1, range, &error), "Out of bounds accepted");
        Require(Mount(packed, mount, &error), error);
        std::string bytes; Require(ReadFile(mount / "Assets/large.bin", bytes, &error) && bytes == large, "Mounted read");
        Require(!fs::exists(mount), "Mount extracted assets");
        Require(Exists(mount / "Assets") && Exists(mount / "Assets/empty"), "Virtual existence");
        InputFile text(mount / "game.plutoproject"); std::string line; std::getline(text, line);
#ifdef _WIN32
        Require(line == "one", "Text-mode CRLF handling");
#else
        Require(line == "one\r", "POSIX text semantics");
#endif
        InputFile binary(mount / "Assets/random.bin", std::ios::binary);
        binary.seekg(262130); binary.read(range.data(), range.size()); Require(range == random.substr(262130, range.size()), "Stream seeking");
        Write(root / "patch/Assets/large.bin", "patched");
        Require(WritePack(root / "patch", root / "patch.plutopack", {}, &error), error);
        Require(Mount(root / "patch.plutopack", mount, &error), error);
        Require(ReadFile(mount / "Assets/large.bin", bytes, &error) && bytes == "patched", "Overlay precedence");
        Require(ReadFile(mount / "Assets/random.bin", bytes, &error) && bytes == random, "Overlay base fallback");
        Require(Files(mount).size() == 4, "Overlay enumeration duplicated entries");
        Write(mount / "unlisted", "loose"); Require(!ReadFile(mount / "unlisted", bytes), "Mounted namespace fell back to loose file");
        Require(Materialize(mount / "Assets/large.bin", &error), error);
        Require(fs::exists(mount / "Assets/large.bin") && !fs::exists(mount / "Assets/random.bin"), "Selective extraction");
        UnmountAll();
        Require(WritePack(source, root / "raw.plutopack", {.compress = false}, &error), error);
        auto raw = Pack::Open(root / "raw.plutopack", &error); Require(raw && raw->Verify(&error), error);
        // Index damage is rejected at mount; payload damage is detected on read.
        fs::copy_file(packed, root / "bad-index.plutopack");
        { std::fstream out(root / "bad-index.plutopack", std::ios::binary | std::ios::in | std::ios::out); out.seekp(-1, std::ios::end); out.put('!'); }
        Require(!Pack::Open(root / "bad-index.plutopack", &error), "Bad index accepted");
        fs::copy_file(root / "raw.plutopack", root / "bad-data.plutopack");
        { std::fstream out(root / "bad-data.plutopack", std::ios::binary | std::ios::in | std::ios::out); out.seekp(40); out.put('!'); }
        auto damaged = Pack::Open(root / "bad-data.plutopack", &error);
        Require(damaged && !damaged->Verify(&error), "Payload damage accepted");
        Require(damaged->Read("Assets/random.bin", 262130, range, &error) && range == random.substr(262130, range.size()), "Unrelated asset was read while seeking");
        Require(pack->ExtractTo(root / "extracted", &error), error);
        Require(ReadFile(root / "extracted/Assets/random.bin", bytes, &error) && bytes == random, "Explicit extraction roundtrip");
        const auto unicode = fs::path(u8"Assets/\u00e9\u65e5.bin");
        Write(root / "unicode" / unicode, "unicode");
        Require(WritePack(root / "unicode", root / "unicode.plutopack", {}, &error), error);
        Require(Mount(root / "unicode.plutopack", root / fs::path(u8"mounted-\u65e5"), &error), error);
        Require(ReadFile(root / fs::path(u8"mounted-\u65e5") / unicode, bytes, &error) && bytes == "unicode", "UTF-8 pack path");
        UnmountAll();
        Legacy(root / "legacy.plutopack", "Assets/old", "old data");
        auto legacy = Pack::Open(root / "legacy.plutopack", &error); Require(bool(legacy), error);
        bytes.resize(8); Require(legacy->Read("Assets/old", 0, bytes, &error) && bytes == "old data", "Legacy read");
        for (const auto &unsafe : {"../escape", "/absolute", "C:drive", "a/../../escape", "a\\escape", "a/NUL", "a/../b"})
        { Legacy(root / "unsafe.plutopack", unsafe, "x"); Require(!Pack::Open(root / "unsafe.plutopack"), "Unsafe path accepted"); }
        fs::resize_file(root / "legacy.plutopack", 18); Require(!Pack::Open(root / "legacy.plutopack"), "Truncation accepted");
        Require(!WritePack(source, source / "self.plutopack", {}, &error), "Recursive output accepted");
        Require(!WritePack(source, source / "..archive.plutopack", {}, &error), "Dot-prefixed recursive output accepted");
        auto before = fs::file_size(packed); Require(!WritePack(root / "missing", packed, {}, &error), "Missing source accepted");
        Require(fs::file_size(packed) == before && Pack::Open(packed)->Verify(), "Failed export damaged old pack");
        Require(WritePack(source, packed, {}, &error), "Repeat export: " + error);
        PackWriteStatistics statistics;
        Require(WritePack(source, packed, {}, &error, &statistics), error);
        Require(statistics.reusedBlocks == 3 && statistics.compressedBlocks == 0,
                "Unchanged compressed blocks were not reused");
        Require(statistics.sourceBytes == large.size() + random.size() + 10, "Source byte accounting");
        const auto savedTime = fs::last_write_time(source / "Assets/large.bin");
        auto changed = large;
        changed[300000] = 'y';
        Write(source / "Assets/large.bin", changed);
        fs::last_write_time(source / "Assets/large.bin", savedTime);
        fs::remove(source / "Assets/empty");
        Require(WritePack(source, packed, {}, &error, &statistics), error);
        Require(statistics.reusedBlocks == 2 && statistics.compressedBlocks == 1,
                "Same-size/timestamp edit did not invalidate its block");
        auto updated = Pack::Open(packed, &error);
        bytes.resize(changed.size());
        Require(updated && updated->Read("Assets/large.bin", 0, bytes, &error) && bytes == changed, "Stale block reused");
        Require(!updated->Contains("Assets/empty"), "Deleted file retained in pack");
        // Corrupt old payloads are cache misses; the authored source repairs them.
        { std::fstream out(packed, std::ios::binary | std::ios::in | std::ios::out); out.seekp(40); out.put('!'); }
        Require(WritePack(source, packed, {}, &error, &statistics) && Pack::Open(packed)->Verify(), "Corrupt cache did not recover");
        Require(statistics.reusedBlocks == 2 && statistics.compressedBlocks == 1, "Corrupt block reused");
        Require(WritePack(source, root / "fresh.plutopack", {.reuseExistingBlocks=false}, &error), error);
        Require(ReadFile(packed, bytes, &error), error);
        std::string fresh;
        Require(ReadFile(root / "fresh.plutopack", fresh, &error) && fresh == bytes, "Incremental pack differs from clean pack");
        Require(WritePack(source, packed, {.compress=false}, &error, &statistics), error);
        Require(statistics.reusedBlocks == 0 && Pack::Open(packed)->Verify(), "Compression setting change reused compressed blocks");
        Write(packed, "invalid old index");
        Require(WritePack(source, packed, {}, &error) && Pack::Open(packed)->Verify(), "Invalid index did not recover");
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark")
        {
            Write(root / "benchmark/source/repeated.bin", std::string(32 * 1024 * 1024, 'x'));
            const auto benchmarkPack = root / "benchmark/content.plutopack";
            Require(WritePack(root / "benchmark/source", benchmarkPack, {}, &error), error);
            std::cout << "mode,elapsed_ms,source_bytes,reused_blocks,compressed_blocks\n";
            for (int sample = 0; sample < 3; ++sample)
                for (const bool reuse : {false, true})
                {
                    Require(WritePack(root / "benchmark/source", benchmarkPack, {.reuseExistingBlocks=reuse}, &error, &statistics), error);
                    std::cout << (reuse ? "reuse" : "recompress") << ',' << statistics.elapsedMs << ',' << statistics.sourceBytes
                              << ',' << statistics.reusedBlocks << ',' << statistics.compressedBlocks << '\n';
                }
        }
        Version3(root);
        BinaryText(root);
        Patching(root);
        Encryption(root);
        std::cout << "Content pack tests passed\n";
        return 0;
    }
    catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}

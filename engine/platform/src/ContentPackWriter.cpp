#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentDigest.h"
#include "ContentPackFormat.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <thread>
#include <map>
#include <set>
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif

// Writes format 3 packs (ContentPackFormat.h, docs/CONTENT_PACKS.md).
namespace PlutoGE::content
{
    using namespace detail;

    namespace
    {
        template<class T> void Put(std::ostream &out, T value)
        {
            for (unsigned i = 0; i < sizeof(T); ++i) out.put(static_cast<char>(static_cast<std::uint64_t>(value) >> (8 * i)));
            if (!out) Fail("Failed to write content pack.");
        }
        void PutString(std::ostream &out, std::string_view text)
        {
            Put(out, static_cast<std::uint32_t>(text.size()));
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
        }

        struct SourceFile
        {
            std::string name;
            std::filesystem::path path;
            std::uint64_t size = 0;
            std::uint32_t payload = 0;
        };

        // A payload to write: its first file's source, and where it goes.
        struct PlannedPayload
        {
            const SourceFile *source = nullptr;
            std::array<std::uint8_t, 16> hash{};
            const Payload *kept = nullptr; // stable layout: the previous pack's payload left in place
            Payload written;
        };

        // The previous pack at the output path: a cache of compressed blocks and, for a stable layout, of placements.
        struct Previous
        {
            std::shared_ptr<Pack> pack;
            std::ifstream input;
            const Index *index = nullptr;
            bool reusable = false; // compressed with the codec and level this write uses
            const PackKey *key = nullptr; // the previous pack's, when it is encrypted
            std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<const Block *>> blocksByCrc; // (crc, raw size)

            bool ReadStored(const Block &block, std::string &stored)
            {
                stored.resize(block.stored);
                input.clear();
                input.seekg(static_cast<std::streamoff>(block.offset));
                input.read(stored.data(), block.stored);
                if (input && key) Crypt(*key, false, block.offset, stored);
                return static_cast<bool>(input);
            }
            // The block's stored bytes when they decode to exactly `raw`. Damaged or mismatched old data is a miss.
            const Block *Match(std::span<const char> raw, std::uint32_t crc, std::string &stored, std::string &decoded)
            {
                const auto found = blocksByCrc.find({crc, static_cast<std::uint32_t>(raw.size())});
                if (found == blocksByCrc.end()) return nullptr;
                for (const auto *block : found->second)
                {
                    decoded.resize(block->raw);
                    try
                    {
                        if (!ReadStored(*block, stored)) continue;
                        Decompress(block->codec, stored, decoded);
                    }
                    catch (const std::exception &) { continue; }
                    if (std::equal(raw.begin(), raw.end(), decoded.begin())) return block;
                }
                return nullptr;
            }
        };

        std::array<std::uint8_t, 16> ShortHash(const ContentDigest &digest)
        {
            std::array<std::uint8_t, 16> hash{};
            std::copy_n(digest.begin(), hash.size(), hash.begin());
            return hash;
        }

        void Pad(std::ostream &out, std::uint64_t to)
        {
            static const std::string zeros(4096, '\0');
            for (auto at = static_cast<std::uint64_t>(out.tellp()); at < to;)
            {
                const auto count = std::min<std::uint64_t>(to - at, zeros.size());
                out.write(zeros.data(), static_cast<std::streamsize>(count));
                at += count;
            }
            if (!out) Fail("Failed to write content pack.");
        }

        std::uint64_t AlignUp(std::uint64_t value, std::uint32_t alignment)
        {
            return alignment <= 1 ? value : (value + alignment - 1) / alignment * alignment;
        }
    }

    bool WritePack(const std::filesystem::path &directory, const std::filesystem::path &output, const PackOptions &options,
                   std::string *error, PackWriteStatistics *statistics)
    {
        const auto started = std::chrono::steady_clock::now();
        if (statistics) *statistics = {};
        // A sibling temporary directory gives this invocation exclusive ownership
        // and permits atomic replacement without deleting an existing good pack.
        std::filesystem::path scratch;
        try
        {
            const auto root = std::filesystem::absolute(directory).lexically_normal();
            const auto destination = std::filesystem::absolute(output).lexically_normal();
            const auto relativeOutput = destination.lexically_relative(root);
            const auto relativeName = relativeOutput.generic_string();
            if (!relativeOutput.empty() && relativeName != ".." && !relativeName.starts_with("../"))
                Fail("Pack output must be outside its source directory.");
            if (!std::filesystem::is_directory(root)) Fail("Pack source directory does not exist: " + root.string());
            const PackCodec codec = options.compress ? options.codec : PackCodec::Raw;
            const int level = options.compress ? options.level : 0;
            if (options.compress && codec != PackCodec::Zlib && codec != PackCodec::Zstd) Fail("Unsupported pack codec.");

            // The files, sorted by folded path, each checked once.
            std::map<std::string, SourceFile> files;
            std::map<std::uint64_t, std::string> hashes; // path hash -> folded name, for collisions
            const auto addName = [&](const std::string &name) {
                if (!SafePath(name)) Fail("Unsafe content pack path: " + name);
                const auto folded = Fold(name);
                const auto [at, inserted] = hashes.emplace(PathHash(name), folded);
                if (!inserted) Fail(at->second == folded ? "Duplicate content pack path." : "Content pack path hash collision: " + name);
            };
            for (const auto &item : std::filesystem::recursive_directory_iterator(root))
            {
                if (item.is_symlink()) Fail("Symlinks are not supported in content packs.");
                if (!item.is_regular_file()) continue;
                const auto utf8 = item.path().lexically_relative(root).generic_u8string();
                SourceFile file{std::string(reinterpret_cast<const char *>(utf8.data()), utf8.size()), item.path(), item.file_size()};
                addName(file.name);
                files.emplace(Fold(file.name), std::move(file));
            }
            for (const auto &deleted : options.deletedPaths)
                addName(deleted);

            // One payload per distinct content (SHA-256), in path order of its first file.
            std::vector<PlannedPayload> plan;
            std::map<std::array<std::uint8_t, 16>, std::uint32_t> payloadsByHash;
            for (auto &[key, file] : files)
            {
                ContentDigest digest;
                std::string hashError;
                if (!HashFileContent(file.path, digest, &hashError)) Fail("Cannot read pack source: " + file.name);
                const auto hash = ShortHash(digest);
                const auto [found, inserted] = payloadsByHash.emplace(hash, static_cast<std::uint32_t>(plan.size()));
                file.payload = found->second;
                if (inserted) plan.push_back({&file, hash});
                else if (statistics) ++statistics->duplicateFiles;
                if (statistics) statistics->sourceBytes += file.size;
            }

            Previous previous;
            if (options.encryptionKey) RegisterPackKey(*options.encryptionKey);
            if ((options.reuseExistingBlocks || options.stableLayout) && std::filesystem::exists(destination))
                previous.pack = Pack::Open(destination);
            if (previous.pack)
            {
                previous.input.open(destination, std::ios::binary);
                previous.index = &PackAccess::IndexOf(*previous.pack);
                if (const auto &previousKey = PackAccess::ImplOf(*previous.pack)->key) previous.key = &*previousKey;
                // An existing pack is only an optimization hint. Corrupt/missing old data falls back to compression,
                // never to stale content. Only blocks this write would produce byte for byte are reused.
                const bool sameSettings = previous.pack->Metadata().formatVersion == 3
                    ? previous.index->codec == codec && previous.index->level == level
                    : codec == PackCodec::Zlib && level == 1; // format 2 compressed with zlib's fastest level
                previous.reusable = options.reuseExistingBlocks && options.compress && sameSettings;
                if (previous.reusable)
                    for (const auto &payload : previous.index->payloads)
                        for (const auto &block : payload.blocks)
                            if (block.codec != Codec::Raw && block.codec != Codec::LegacyXor)
                                previous.blocksByCrc[{block.crc, block.raw}].push_back(&block);
            }

            std::string raw(BlockSize, '\0'), stored, decoded;
            // Stable layout: payloads whose content the previous pack holds stay where they were, when every block
            // still decodes to the source (and the gaps stay small enough to keep).
            if (options.stableLayout && previous.pack && previous.pack->Metadata().formatVersion == 3)
            {
                std::map<std::array<std::uint8_t, 16>, const Payload *> previousByHash;
                std::uint64_t previousEnd = HeaderSize;
                for (const auto &payload : previous.index->payloads)
                {
                    previousByHash.emplace(payload.hash, &payload);
                    for (const auto &block : payload.blocks) previousEnd = std::max(previousEnd, block.offset + block.stored);
                }
                std::uint64_t keptBytes = 0;
                for (auto &payload : plan)
                {
                    const auto found = previousByHash.find(payload.hash);
                    if (found == previousByHash.end() || found->second->size != payload.source->size || found->second->blocks.empty())
                        continue;
                    std::ifstream in(payload.source->path, std::ios::binary);
                    bool intact = true;
                    for (const auto &block : found->second->blocks)
                    {
                        in.read(raw.data(), block.raw);
                        decoded.resize(block.raw);
                        try
                        {
                            intact = in && previous.ReadStored(block, stored);
                            if (intact) Decompress(block.codec, stored, decoded);
                        }
                        catch (const std::exception &) { intact = false; }
                        if (!intact || Crc(decoded) != block.crc || !std::equal(decoded.begin(), decoded.end(), raw.begin())) { intact = false; break; }
                    }
                    if (!intact) continue;
                    payload.kept = found->second;
                    for (const auto &block : found->second->blocks) keptBytes += block.stored;
                }
                // Too much of the old file is gaps: compact to a fresh layout.
                const auto previousPayloadBytes = previousEnd - HeaderSize;
                if (previousPayloadBytes > 0 && double(previousPayloadBytes - keptBytes) > options.compactionThreshold * double(previousPayloadBytes))
                    for (auto &payload : plan) payload.kept = nullptr;
            }

            std::filesystem::create_directories(destination.parent_path());
            for (unsigned i = 0; i < 10000; ++i)
            {
                auto candidate = destination;
                candidate += ".writing-" + std::to_string(i);
                if (std::filesystem::create_directory(candidate)) { scratch = candidate; break; }
            }
            if (scratch.empty()) Fail("Cannot reserve temporary pack output.");
            const auto temporary = scratch / "content";
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            Pad(out, HeaderSize);

            // Kept payloads first, at their old offsets (in offset order), then everything else after them.
            std::vector<PlannedPayload *> kept;
            for (auto &payload : plan) if (payload.kept) kept.push_back(&payload);
            std::sort(kept.begin(), kept.end(), [](const auto *a, const auto *b) { return a->kept->blocks.front().offset < b->kept->blocks.front().offset; });
            for (auto *payload : kept)
            {
                Pad(out, payload->kept->blocks.front().offset);
                payload->written = *payload->kept;
                for (const auto &block : payload->kept->blocks)
                {
                    if (!previous.ReadStored(block, stored)) Fail("Cannot reread the previous content pack.");
                    if (options.encryptionKey) Crypt(*options.encryptionKey, false, block.offset, stored);
                    out.write(stored.data(), block.stored);
                }
                if (statistics)
                {
                    ++statistics->keptPayloads;
                    for (const auto &block : payload->kept->blocks) statistics->storedBytes += block.stored;
                }
            }
            // New payloads: blocks are read (and matched against the previous pack) in order on this thread, compressed
            // a batch at a time on every core, then written in order, so the output does not depend on the thread count.
            struct PendingBlock
            {
                PlannedPayload *payload = nullptr;
                bool startsPayload = false;
                std::string raw, stored;
                Block block;
                bool reused = false, compressed = false;
            };
            std::vector<PendingBlock> batch;
            const std::size_t workers = std::max(1u, std::thread::hardware_concurrency());
            const std::size_t batchLimit = workers * 4;
            const auto flush = [&]
            {
                std::vector<std::future<void>> running;
                for (std::size_t worker = 0; worker < workers && worker < batch.size(); ++worker)
                    running.push_back(std::async(std::launch::async, [&, worker] {
                        for (std::size_t i = worker; i < batch.size(); i += workers)
                        {
                            auto &pending = batch[i];
                            if (pending.reused || !options.compress) continue;
                            if (auto compressed = Compress(codec, level, pending.raw))
                            {
                                pending.stored = std::move(*compressed);
                                pending.compressed = true;
                            }
                        }
                    }));
                for (auto &task : running) task.get();
                for (auto &pending : batch)
                {
                    if (pending.startsPayload) Pad(out, AlignUp(static_cast<std::uint64_t>(out.tellp()), options.alignment));
                    auto block = pending.block;
                    block.offset = static_cast<std::uint64_t>(out.tellp());
                    auto &bytes = pending.reused || pending.compressed ? pending.stored : pending.raw;
                    block.stored = static_cast<std::uint32_t>(bytes.size());
                    if (pending.compressed) block.codec = static_cast<Codec>(codec);
                    if (options.encryptionKey) Crypt(*options.encryptionKey, false, block.offset, bytes);
                    out.write(bytes.data(), block.stored);
                    if (statistics)
                    {
                        statistics->reusedBlocks += pending.reused;
                        statistics->compressedBlocks += pending.compressed;
                        statistics->storedBytes += block.stored;
                    }
                    pending.payload->written.blocks.push_back(block);
                }
                batch.clear();
            };
            for (auto &payload : plan)
            {
                if (payload.kept) continue;
                payload.written.hash = payload.hash;
                payload.written.size = payload.source->size;
                std::ifstream in(payload.source->path, std::ios::binary);
                if (!in) Fail("Cannot open pack source: " + payload.source->name);
                bool first = true;
                if (payload.source->size == 0)
                {
                    // No blocks: still aligned like any other payload start.
                    flush();
                    Pad(out, AlignUp(static_cast<std::uint64_t>(out.tellp()), options.alignment));
                }
                for (std::uint64_t remaining = payload.source->size; remaining;)
                {
                    const auto count = static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, BlockSize));
                    PendingBlock pending;
                    pending.payload = &payload;
                    pending.startsPayload = first;
                    pending.raw.resize(count);
                    in.read(pending.raw.data(), count);
                    if (!in) Fail("Cannot read pack source: " + payload.source->name);
                    pending.block = Block{0, count, count, Crc(pending.raw), Codec::Raw};
                    if (const Block *reused = previous.reusable ? previous.Match(pending.raw, pending.block.crc, stored, decoded) : nullptr)
                    {
                        pending.reused = true;
                        pending.stored = stored;
                        pending.block.codec = reused->codec;
                    }
                    batch.push_back(std::move(pending));
                    if (batch.size() >= batchLimit) flush();
                    first = false;
                    remaining -= count;
                }
                if (in.peek() != EOF) Fail("Source changed while packing: " + payload.source->name);
            }
            flush();
            const auto indexOffset = static_cast<std::uint64_t>(out.tellp());

            // The index: metadata, payloads, then entries by path (with names when kept).
            std::ostringstream index(std::ios::binary);
            Put(index, std::uint32_t{1});
            Put(index, options.contentVersion);
            Put(index, options.baseVersion);
            PutString(index, options.group);
            Put(index, static_cast<std::uint8_t>(codec));
            Put(index, static_cast<std::uint32_t>(level));
            Put(index, static_cast<std::uint8_t>(options.nameTable ? 1 : 0));
            Put(index, static_cast<std::uint32_t>(plan.size()));
            for (const auto &payload : plan)
            {
                index.write(reinterpret_cast<const char *>(payload.written.hash.data()), static_cast<std::streamsize>(payload.written.hash.size()));
                Put(index, payload.written.size);
                Put(index, static_cast<std::uint32_t>(payload.written.blocks.size()));
                for (const auto &block : payload.written.blocks)
                {
                    Put(index, block.offset);
                    Put(index, block.stored);
                    Put(index, block.crc);
                    Put(index, static_cast<std::uint8_t>(block.codec));
                }
            }
            std::vector<std::pair<std::string, std::uint32_t>> entries;
            for (const auto &[key, file] : files) entries.emplace_back(file.name, file.payload);
            for (const auto &deleted : options.deletedPaths) entries.emplace_back(deleted, TombstonePayload);
            Put(index, static_cast<std::uint32_t>(entries.size()));
            for (const auto &[name, payload] : entries)
            {
                Put(index, PathHash(name));
                Put(index, payload);
                if (options.nameTable) PutString(index, name);
            }
            auto storedIndex = CompressIndex(index.str());
            if (options.encryptionKey) Crypt(*options.encryptionKey, true, indexOffset, storedIndex);
            if (storedIndex.size() > MaxIndexSize) Fail("Content pack index is too large.");
            out.write(storedIndex.data(), static_cast<std::streamsize>(storedIndex.size()));
            out.seekp(0);
            out.write("PLUTOPK3", 8);
            Put(out, std::uint32_t{3});
            Put(out, BlockSize);
            Put(out, indexOffset);
            Put(out, static_cast<std::uint64_t>(storedIndex.size()));
            Put(out, Crc(storedIndex));
            Put(out, options.encryptionKey ? IndexZstd | Encrypted : IndexZstd);
            out.close();
            if (!out) Fail("Failed to finish content pack.");
            previous.input.close();
            previous.pack.reset();

            // Verification opens the pack like a game: with its key registered.
            if (options.encryptionKey) RegisterPackKey(*options.encryptionKey);
            auto verification = Pack::Open(temporary, error);
            if (!verification || !verification->Verify(error)) Fail(error && !error->empty() ? *error : "Pack verification failed.");
            verification.reset();
#ifdef _WIN32
            if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) Fail("Cannot replace content pack.");
#else
            std::filesystem::rename(temporary, destination);
#endif
            std::filesystem::remove(scratch);
            if (statistics) statistics->elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            if (error) error->clear();
            return true;
        }
        catch (const std::exception &e)
        {
            if (!scratch.empty()) { std::error_code ignored; std::filesystem::remove_all(scratch, ignored); }
            if (error) *error = e.what();
            return false;
        }
    }
}

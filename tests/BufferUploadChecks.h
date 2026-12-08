#pragma once
#include "PlutoGE/render/rhi/Resource.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// Multiple copies of mutable CPU input, partial destination updates, arena
// rollover and more submissions than in-flight slots. Every GPU snapshot must
// retain the values from its own submission rather than a later CPU write.
template<class Device>
void CheckLargeBufferUploads(Device &device)
{
    using namespace PlutoGE::render::rhi;
    constexpr std::size_t partSize = 9 * 1024 * 1024;
    constexpr int frames = 7;
    Buffer destination(device, device.CreateBuffer({partSize * 2, BufferUsage::Storage, "Upload regression"}));
    std::vector<std::byte> input(partSize);
    auto &context = device.GetImmediateContext();
    int completed = 0;
    double recordingMs = 0;
    for (int frame = 0; frame < frames; ++frame)
    {
        context.BeginFrame();
        const auto start = std::chrono::steady_clock::now();
        for (unsigned part = 0; part < 2; ++part)
        {
            std::fill(input.begin(), input.end(), std::byte(frame * 2 + part + 1));
            device.UpdateBuffer(destination.Get(), part * partSize, input);
        }
        std::fill(input.begin(), input.end(), std::byte{255});
        recordingMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (!context.QueueBufferReadback(destination.Get(), partSize * 2, [&, frame](std::span<const std::byte> snapshot) {
            if (snapshot.size() != partSize * 2) throw std::runtime_error("Upload readback size changed");
            for (unsigned part = 0; part < 2; ++part)
                if (!std::all_of(snapshot.begin() + part * partSize, snapshot.begin() + (part + 1) * partSize,
                                [=](std::byte value) { return value == std::byte(frame * 2 + part + 1); }))
                    throw std::runtime_error("In-flight staging upload was overwritten or copied to the wrong offset");
            ++completed;
        })) throw std::runtime_error("Upload readback could not be queued");
        context.Submit();
    }
    for (int frame = 0; frame < 3; ++frame) { context.BeginFrame(); context.Submit(); }
    if (completed != frames) throw std::runtime_error("Upload callbacks did not complete");
    std::cout << "PASS: staged uploads, offsets, CPU source lifetime, arena rollover and in-flight reuse; "
              << recordingMs / frames << " ms CPU recording per 18 MiB\n";
}

// Consecutive recorded updates share one barrier pair; an update overlapping a queued one starts a new batch, so
// later writes still win. Inline and staged updates mix in either order.
template<class Device>
void CheckBatchedBufferUploads(Device &device)
{
    using namespace PlutoGE::render::rhi;
    constexpr std::size_t smallSize = 256, largeSize = 128 * 1024;
    Buffer small(device, device.CreateBuffer({smallSize, BufferUsage::Storage, "Batched upload small"}));
    Buffer large(device, device.CreateBuffer({largeSize, BufferUsage::Storage, "Batched upload large"}));
    const auto fill = [](std::size_t size, int value) { return std::vector<std::byte>(size, std::byte(value)); };
    auto &context = device.GetImmediateContext();
    std::vector<std::byte> smallResult, largeResult;
    context.BeginFrame();
    device.UpdateBuffer(small.Get(), 0, fill(64, 1));
    device.UpdateBuffer(small.Get(), 64, fill(64, 2));
    device.UpdateBuffer(large.Get(), 0, fill(largeSize, 5));  // staged
    device.UpdateBuffer(small.Get(), 0, fill(64, 3));         // overlaps the first: a second batch
    device.UpdateBuffer(large.Get(), 0, fill(64, 6));         // inline after the staged copy
    const auto readback = [&](BufferHandle buffer, std::vector<std::byte> &result)
    {
        if (!context.QueueBufferReadback(buffer, 128, [&](std::span<const std::byte> bytes) { result.assign(bytes.begin(), bytes.end()); }))
            throw std::runtime_error("Batched upload readback could not be queued");
    };
    readback(small.Get(), smallResult);
    readback(large.Get(), largeResult);
    context.Submit();
    const auto stats = device.GetTimingStats();
    for (int frame = 0; frame < 3; ++frame) { context.BeginFrame(); context.Submit(); }
    const auto expect = [](const std::vector<std::byte> &bytes, int first, int second, const char *message)
    {
        if (bytes.size() != 128 ||
            !std::all_of(bytes.begin(), bytes.begin() + 64, [=](std::byte value) { return value == std::byte(first); }) ||
            !std::all_of(bytes.begin() + 64, bytes.end(), [=](std::byte value) { return value == std::byte(second); }))
            throw std::runtime_error(message);
    };
    expect(smallResult, 3, 2, "A batched upload lost the order of overlapping writes");
    expect(largeResult, 6, 5, "An inline upload did not follow the staged copy it overlaps");
    if (stats.bufferUploads != 5 || stats.bufferUploadBatches != 2)
        throw std::runtime_error("Recorded buffer uploads were not batched (" + std::to_string(stats.bufferUploads) +
                                 " uploads in " + std::to_string(stats.bufferUploadBatches) + " batches)");
    std::cout << "PASS: 5 buffer uploads recorded in 2 batches, overlapping writes ordered\n";
}

// WriteTextureRows refreshes a float texture a band of rows per frame (how the terrain sun occlusion layer is refreshed):
// the named rows take the new texels, the others keep theirs, and requests the texture cannot take are refused.
template<class Device>
void CheckTextureRowWrites(Device &device)
{
    using namespace PlutoGE::render::rhi;
    constexpr std::uint32_t width = 8, height = 6;
    TextureDescriptor descriptor;
    descriptor.width = width;
    descriptor.height = height;
    descriptor.format = Format::R32G32B32A32Float;
    descriptor.usage = TextureUsage::Sampled;
    descriptor.debugName = "Row writes";
    descriptor.mipLevels = 1;
    const std::vector<float> initial(std::size_t(width) * height * 4, 1.0f);
    Texture texture(device, device.CreateTexture(descriptor, std::as_bytes(std::span(initial))));
    const auto rowsOf = [&](std::uint32_t count, float value) { return std::vector<float>(std::size_t(width) * count * 4, value); };
    auto &context = device.GetImmediateContext();
    const auto band = [&](std::uint32_t first, std::uint32_t count, float value)
    {
        context.BeginFrame();
        const auto rows = rowsOf(count, value);
        if (!device.WriteTextureRows(texture.Get(), first, count, std::as_bytes(std::span(rows))))
            throw std::runtime_error("WriteTextureRows refused a valid band");
        context.Submit();
    };
    band(1, 2, 2.0f);
    band(4, 2, 3.0f);
    band(2, 1, 4.0f); // a later band over an earlier one wins
    for (int frame = 0; frame < 3; ++frame) { context.BeginFrame(); context.Submit(); }
    const auto pixels = device.ReadTextureRgbaFloat(texture.Get());
    const float expected[height] = {1.0f, 2.0f, 4.0f, 1.0f, 3.0f, 3.0f};
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width * 4; ++x)
            if (pixels.at(std::size_t(y) * width * 4 + x) != expected[y])
                throw std::runtime_error("WriteTextureRows row " + std::to_string(y) + " holds " +
                                         std::to_string(pixels[std::size_t(y) * width * 4 + x]));

    const auto oneRow = rowsOf(1, 5.0f);
    const auto twoRows = rowsOf(2, 5.0f);
    if (device.WriteTextureRows(texture.Get(), height, 1, std::as_bytes(std::span(oneRow))) ||
        device.WriteTextureRows(texture.Get(), height - 1, 2, std::as_bytes(std::span(twoRows))) ||
        device.WriteTextureRows(texture.Get(), 0, 2, std::as_bytes(std::span(oneRow))))
        throw std::runtime_error("WriteTextureRows accepted rows outside the texture or the wrong amount of data");
    descriptor.mipLevels = 0; // a mip chain would go stale
    Texture mipped(device, device.CreateTexture(descriptor, std::as_bytes(std::span(initial))));
    if (device.WriteTextureRows(mipped.Get(), 0, 1, std::as_bytes(std::span(oneRow))))
        throw std::runtime_error("WriteTextureRows accepted a texture with mips");
    std::cout << "PASS: texture row bands written across frames without waiting; other rows kept; bad requests refused\n";
}


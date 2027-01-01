#pragma once

#include "test_files.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/strings/string.hpp>

#include <ludus/audio/content/definitions.h>
#include <ludus/audio/source_import/message.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>

#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string_view>

/// Scratch content project shared by the importer tests.
namespace import_fixture
{
using namespace ludus::foundation;
namespace files = ludus::test_support;
namespace content = ludus::content;
using ContentStatus = content::Status;
using ludus::audio::source_import::ImportMessage;
inline constexpr std::string_view CUE = "source/cue";

class Project final
{
public:
    Project()
    {
        REQUIRE(files::CreateScratchDirectory("ludus-audio-import", mRoot) == true);
    }
    ~Project()
    {
        (void)files::RemoveTree(GetRoot());
    }
    Project(const Project&) = delete;
    Project& operator=(const Project&) = delete;
    [[nodiscard]] std::string_view GetRoot() const noexcept
    {
        return {mRoot.GetData(), mRoot.GetSize()};
    }
    [[nodiscard]] content::Digest GetDigest(std::string_view path) const
    {
        content::Bytes bytes;
        REQUIRE(content::ReadFile(GetRoot(), path, content::MAX_SAVE_BYTES, bytes) == ContentStatus::Ok);
        return content::Hash(bytes.Data());
    }
    [[nodiscard]] bool HasFile(std::string_view path) const
    {
        content::Bytes bytes;
        return content::ReadFile(GetRoot(), path, content::MAX_SAVE_BYTES, bytes) == ContentStatus::Ok;
    }
    void Write(std::string_view path, std::span<const uint8> bytes) const
    {
        content::Text<content::MAX_ROOT_BYTES> full;
        ImportMessage joined;
        joined.Append(GetRoot()).Append("/").Append(path);
        REQUIRE(full.Set(joined.GetView()) == true);
        REQUIRE(files::WriteFile(full.View(), bytes) == true);
    }
    /// Add or replace a row without the importer, as another tool would.
    void AddRow(std::string_view id, std::string_view path, content::Kind kind) const
    {
        content::Catalog catalog;
        content::Bytes bytes;
        content::Diagnostic diagnostic;
        if (content::ReadFile(GetRoot(), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) == ContentStatus::Ok)
        {
            REQUIRE(catalog.Read(bytes.String(), diagnostic) == ContentStatus::Ok);
        }
        content::Resource row;
        REQUIRE(row.Id.Set(id) == true);
        REQUIRE(row.Path.Set(path) == true);
        row.Type = kind;
        content::Catalog next;
        for (const content::Resource& entry : catalog.Entries())
        {
            if (entry.Id.View() != id)
            {
                REQUIRE(next.Put(entry) == ContentStatus::Ok);
            }
        }
        REQUIRE(next.Put(row) == ContentStatus::Ok);
        REQUIRE(next.Write(bytes) == ContentStatus::Ok);
        Write("catalog.json", bytes.Data());
    }
    void AddLoopingMusic(uint64 loopEnd) const
    {
        ludus::audio::content::Music music;
        REQUIRE(music.Id.Set("music/theme") == true);
        REQUIRE(music.Source.Set(CUE) == true);
        REQUIRE(music.Bus.Set("master") == true);
        music.Region.Enabled = true;
        music.Region.End = loopEnd;
        content::Bytes bytes;
        REQUIRE(ludus::audio::content::WriteMusic(music, bytes) == ContentStatus::Ok);
        Write("theme.json", bytes.Data());
        AddRow("music/theme", "theme.json", content::Kind::Music);
    }

private:
    String mRoot;
};

inline bool Contains(const ImportMessage& message, std::string_view text)
{
    return message.GetView().find(text) != std::string_view::npos;
}
} // namespace import_fixture

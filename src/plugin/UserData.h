#pragma once

#include <juce_core/juce_core.h>
#include <filesystem>

namespace bsl {
struct UserDataImportResult
{
    int copied = 0;
    int failed = 0;
    int skippedDirectories = 0;
};

// Native backups preserve user menu folders and nested categories. Factory
// content is deliberately excluded. Never follow links outside the user tree.
inline UserDataImportResult copyNativeUserData(const juce::File& source, const juce::File& destination)
{
    UserDataImportResult result;
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(source.getFullPathName().toStdString(), error);
    if (error) { ++result.failed; return result; }
    const auto targetRoot = std::filesystem::weakly_canonical(destination.getFullPathName().toStdString(), error);
    if (error) { ++result.failed; return result; }
    const auto relative = targetRoot.lexically_relative(root);
    if (relative.empty() || relative == "." || (!relative.empty() && *relative.begin() != ".."))
    {
        ++result.failed;
        return result;
    }
    for (const auto* category : { "Presets", "Kits", "Randomizers" })
    {
        const auto input = source.getChildFile("User").getChildFile(category);
        const auto output = destination.getChildFile("User").getChildFile(category);
        if (input.isSymbolicLink()) { ++result.failed; continue; }
        const auto copyDirectory = [&](const auto& self, const juce::File& from,
                                       const juce::File& to) -> void {
            if (to.isSymbolicLink()) { ++result.failed; return; }
            for (const auto& file : from.findChildFiles(juce::File::findFilesAndDirectories, false))
            {
                const auto target = to.getChildFile(file.getFileName());
                if (file.isSymbolicLink() || target.isSymbolicLink()) { ++result.failed; continue; }
                if (file.isDirectory()) { self(self, file, target); continue; }
                error.clear();
                if (std::filesystem::equivalent(file.getFullPathName().toStdString(),
                                                target.getFullPathName().toStdString(), error))
                    continue;
                juce::TemporaryFile staged(target);
                if (to.createDirectory().wasOk() && file.copyFileTo(staged.getFile()))
                {
                    error.clear();
                    std::filesystem::rename(staged.getFile().getFullPathName().toStdString(),
                                            target.getFullPathName().toStdString(), error);
                    if (!error) { ++result.copied; continue; }
                }
                ++result.failed;
            }
        };
        if (source.getChildFile("User").isSymbolicLink()
            || destination.getChildFile("User").isSymbolicLink()) { ++result.failed; continue; }
        copyDirectory(copyDirectory, input, output);
    }
    return result;
}

inline UserDataImportResult exportUserData(const juce::File& source, const juce::File& destination)
{
    auto result = copyNativeUserData(source, destination);
    if (result.failed == 0)
    {
        const auto marker = destination.getChildFile("BeatScholarUserData.txt");
        juce::TemporaryFile staged(marker);
        if (marker.isSymbolicLink() || !destination.createDirectory().wasOk()
            || !staged.getFile().replaceWithText("Beat Scholar Linux user data v1\n"))
            ++result.failed;
        else
        {
            std::error_code error;
            std::filesystem::rename(staged.getFile().getFullPathName().toStdString(),
                                    marker.getFullPathName().toStdString(), error);
            if (error) ++result.failed;
        }
    }
    return result;
}

// Original imports direct children of these categories by basename, into the
// category root (not its User subdirectory). It does not recursively copy.
inline UserDataImportResult importUserData(const juce::File& source, const juce::File& destination)
{
    if (source.getChildFile("BeatScholarUserData.txt").loadFileAsString().trim()
        == "Beat Scholar Linux user data v1")
        return copyNativeUserData(source, destination);
    UserDataImportResult result;
    for (const auto* category : { "Presets", "Kits", "Step Randomizer" })
    {
        const auto input = source.getChildFile(category);
        const auto output = destination.getChildFile(category);
        for (const auto& file : input.findChildFiles(juce::File::findFilesAndDirectories, false))
        {
            if (file.isDirectory())
            {
                ++result.skippedDirectories;
                continue;
            }
            const auto target = output.getChildFile(file.getFileName());
            // Selecting the data root itself must not remove its own source.
            std::error_code error;
            const auto sourcePath = std::filesystem::path(file.getFullPathName().toStdString());
            const auto targetPath = std::filesystem::path(target.getFullPathName().toStdString());
            if (file == target || std::filesystem::equivalent(sourcePath, targetPath, error))
                continue;
            // Stage beside the destination so a failed copy cannot destroy it.
            // Rename replaces an ordinary existing file atomically on Linux.
            juce::TemporaryFile staged(target);
            if (output.createDirectory().wasOk() && file.copyFileTo(staged.getFile()))
            {
                error.clear();
                std::filesystem::rename(staged.getFile().getFullPathName().toStdString(), targetPath, error);
                if (!error)
                {
                    ++result.copied;
                    continue;
                }
            }
            ++result.failed;
        }
    }
    return result;
}
} // namespace bsl

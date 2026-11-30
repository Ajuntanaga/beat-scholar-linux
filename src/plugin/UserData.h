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

// Original imports direct children of these categories by basename, into the
// category root (not its User subdirectory). It does not recursively copy.
inline UserDataImportResult importUserData(const juce::File& source, const juce::File& destination)
{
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

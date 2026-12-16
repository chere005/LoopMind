#pragma once
#include "Project.h"

namespace lm
{
inline juce::String suggestedProjectName (const juce::File& root, juce::Time date)
{
    const auto prefix = date.formatted ("%Y-%m-%d") + "-";
    for (int n = 1; ; ++n)
    {
        const auto name = prefix + juce::String (n);
        const auto folder = root.getChildFile (name);
        if (! folder.exists() && ! folder.isSymbolicLink())
            return name;
    }
}

class ProjectWriter final : public juce::Thread
{
public:
    ProjectWriter() : Thread ("LoopMind project writer") {}
    ~ProjectWriter() override { waitForThreadToExit (-1); }
    ProjectIO::SaveJob job;
    juce::String error;
    bool success = false;
    void run() override
    {
        success = job.commit (error);
        job.assets.clear();
        job.manifest = juce::var();
    }
};


// A recovery copy has its own lifetime. It never becomes the destination of Save.
class ProjectDraft
{
public:
    const juce::File& folder() const { return location; }

    bool prepare (const Engine& engine, const ProjectInfo& info, const juce::File& root,
                  ProjectIO::SaveJob& job, juce::String& error)
    {
        if (location == juce::File())
            location = root.getChildFile ("Unsaved-" + juce::Uuid().toString());
        job.previousClips = clips;
        return ProjectIO::prepareSave (engine, info, location, job, error);
    }

    void failed() { clips.clear(); }
    void committed (const ProjectIO::SaveJob& job)
    {
        clips = job.clips;
        const auto& created = job.created;
        for (const auto& file : created)
            files.addIfNotAlreadyThere (file);
    }

    bool capture (const Engine& engine, const ProjectInfo& info, const juce::File& root, juce::String& error)
    {
        ProjectIO::SaveJob job;
        if (! prepare (engine, info, root, job, error) || ! job.commit (error)) return false;
        committed (job);
        return true;
    }

    // Only remove files this instance wrote. Leave unknown files and links alone.
    bool clear()
    {
        const auto path = location;
        location = juce::File();
        clips.clear();
        if (path == juce::File())
            return true;
        if (path.isDirectory() && ! path.isSymbolicLink())
        {
            for (const auto& file : files)
                if (file.getParentDirectory() == path && file.existsAsFile() && ! file.isSymbolicLink())
                    file.deleteFile();
            path.deleteFile();   // succeeds only for an empty directory
        }
        files.clear();
        return ! path.exists();
    }

private:
    std::vector<ProjectIO::SaveJob::ClipAsset> clips;
    juce::File location;
    juce::Array<juce::File> files;
};
}

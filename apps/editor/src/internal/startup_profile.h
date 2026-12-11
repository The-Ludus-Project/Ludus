#pragma once

#include <QString>

namespace ludus::editor
{
class MainWindow;

// Owns the opt-in native startup capture and its isolated state.
class StartupProfile final
{
public:
    ~StartupProfile();
    [[nodiscard]] bool Prepare(int& inoutArgumentCount, char** arguments);
    [[nodiscard]] bool IsEnabled() const noexcept;
    [[nodiscard]] QString GetLogDirectory() const;
    [[nodiscard]] QString GetWorkspaceSettingsFile() const;
    [[nodiscard]] bool PreparePreferences() const;
    void Observe(MainWindow& inoutWindow);
    [[nodiscard]] bool WriteTrace();

private:
    QString mTracePath;
    QString mStateDirectory;
    bool mIsCapturing = false;
};
} // namespace ludus::editor

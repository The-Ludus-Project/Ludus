#pragma once

#include "internal/project_files.h"

#include <QDialog>
#include <QString>

namespace ludus::editor
{
/// Preview one removal at a time. The shell checks project ownership again after acceptance.
class ProjectRestoreDialog final : public QDialog
{
public:
    ProjectRestoreDialog(const QString& root, QWidget* parent);
    /// The original paths shown to the user. Valid until the selection changes or the dialog closes.
    [[nodiscard]] const ProjectRemoval& GetRemoval() const;

private:
    ProjectRemoval mRemoval;
};
} // namespace ludus::editor

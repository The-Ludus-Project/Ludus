#pragma once

#include <QString>

class QFormLayout;
class QLabel;
class QWidget;

namespace ludus::editor
{
class DisclosureButton;

/// Adds a full-width disclosure header and its content to a render graph's Properties or settings dialog.
/// Both start in the state given by isExpanded; the header keeps the chevron on the left in either state.
DisclosureButton& AddGraphDisclosureSection(QFormLayout& inoutForm,
                                            QWidget& inoutParent,
                                            const QString& title,
                                            QWidget& inoutContent,
                                            bool isExpanded);

/// Puts the form on the same label and field columns as the other registered forms under inoutRoot.
void AddGraphPropertiesGrid(QFormLayout& inoutForm, QWidget& inoutRoot);

/// Makes the subtle full-width rule above the graph summary.
QWidget& MakeGraphPropertiesSeparator(QWidget& inoutParent);

/// Adds explanatory text next to the fields it describes, in the form's field column.
void AddGraphPropertiesHelp(QFormLayout& inoutForm, QLabel& inoutHelp);
} // namespace ludus::editor

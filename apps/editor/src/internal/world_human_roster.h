#pragma once

#include "internal/world_human.h"
#include "internal/world_human_worker.h"

#include <QJsonObject>
#include <QList>
#include <QString>

// People of a roster file, resolved by the population solver (human_population.h). A roster decides every person
// together, so that its quotas hold: one person's face and appearance are known only after all of them are cooked.
// Contract: docs/architecture/human-character-generation.md#choose-a-roster-member-in-world.

namespace ludus::editor
{
/// A person a folder's rosters offer.
struct HumanRosterMember final
{
    /// Roster file, relative to the human's folder.
    QString Roster;
    /// Persistent ID as the roster spells it, a decimal uint64.
    QString Person;
    QString Name;
};
/// The recipe files a person resolves to, relative to the human's folder.
struct HumanRosterChoice final
{
    HumanRosterMember Member;
    QString Build;
    QString Face;
    QString Appearance;
};
/// Everyone in a roster, or why it has no answer.
struct HumanRosterResult final
{
    QList<HumanRosterChoice> People;
    /// What to change in the roster or the folder; empty on success.
    QString Problem;
};

/// List everyone in the folder's `rosters` without resolving them. A roster that cannot be read is skipped.
/// @param outProblem The first such roster and what to change in it; empty when there is none.
[[nodiscard]] QList<HumanRosterMember>
ListHumanRosterMembers(const QString& projectRoot, const QString& folder, QString& outProblem);
/// Resolve everyone in a roster. This cooks each person's body, face and skin, so call it away from the GUI thread.
/// @param isWanted Asked between two files and two people. Once it returns false the cook ends with an empty result.
[[nodiscard]] HumanRosterResult CookHumanRoster(const QString& projectRoot,
                                                const QString& folder,
                                                const QString& roster,
                                                const HumanWorker::IsWanted& isWanted);
/// Ask for a person. Hair, which no roster describes, stays. A locked face that the person does not have is a question.
[[nodiscard]] HumanProposal ProposeHumanMember(const HumanRecipe& current, const HumanRosterChoice& choice);

/// A human that waits for a person.
struct HumanMemberRequest final
{
    /// Entity key of the human.
    QString Entity;
    /// Its component when it asked. The person is wanted only while it stays the same.
    QJsonObject Human;
    HumanRosterMember Member;
};
} // namespace ludus::editor

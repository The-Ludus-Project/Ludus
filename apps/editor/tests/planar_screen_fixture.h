#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace ludus::editor::tests
{
/// The centred two-copy slit from the World contract. Table slots differ from persistent IDs.
inline QJsonObject MakeSlitConstruction(foundation::float64 pitch = 0.2)
{
    using namespace Qt::StringLiterals;
    return {
        {"version"_L1, 1},
        {"strictSlits"_L1, true},
        {"root"_L1, 40},
        {"nodes"_L1,
         QJsonArray{
             QJsonObject{{"id"_L1, 20}, {"operation"_L1, "strip"_L1}, {"centreU"_L1, 0}, {"width"_L1, 0.04}},
             QJsonObject{{"id"_L1, 10}, {"operation"_L1, "plane"_L1}},
             QJsonObject{{"id"_L1, 30},
                         {"operation"_L1, "linearArray"_L1},
                         {"first"_L1, 20},
                         {"enabled"_L1, true},
                         {"count"_L1, 2},
                         {"pitch"_L1, pitch},
                         {"centred"_L1, true}},
             QJsonObject{{"id"_L1, 40},
                         {"operation"_L1, "difference"_L1},
                         {"first"_L1, 10},
                         {"second"_L1, 30},
                         {"enabled"_L1, true}},
         }},
    };
}
} // namespace ludus::editor::tests

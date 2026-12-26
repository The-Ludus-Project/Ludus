#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/identity_records/world_query.h>

namespace
{
using namespace ludus::content::identity_records;
namespace parsing = ludus::foundation::parsing;

constexpr char SCHEMA[] = R"({"id":"stage","components":[
    {"id":"Group.Key","properties":[]},
    {"id":"lamp","properties":[{"id":"enabled","type":"boolean"},{"id":"kind","type":"enum","choices":["spot","point"]}]}
]})";
constexpr char ORIGINAL[] = R"({"version":1,"schema":"stage","entities":[
  {"id":"rig","components":{},"scene":{"parent":"","position":[0,0,0]}},
  {"id":"b","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}}},
  {"id":"a","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}},"scene":{"parent":"rig"}}
]})";
constexpr char MOVED[] = R"({"version":1,"schema":"stage","entities":[
  {"id":"a","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}},"scene":{"parent":"rig"}},
  {"id":"rig","components":{},"scene":{"parent":"","position":[1,0,0]}},
  {"id":"b","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}}}
]})";
constexpr char DETACHED[] = R"({"version":1,"schema":"stage","entities":[
  {"id":"a","name":"Same","components":{"lamp":{"enabled":true,"kind":"spot"}},"scene":{"parent":"rig"}},
  {"id":"rig","components":{},"scene":{"parent":"","position":[0,0,0]}},
  {"id":"b","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}}}
]})";
constexpr char RECREATED[] = R"({"version":1,"schema":"stage","entities":[
  {"id":"new","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}}},
  {"id":"b","name":"Same","components":{"Group.Key":{},"lamp":{"enabled":true,"kind":"spot"}}}
]})";
} // namespace

bool ExerciseInstalledWorldQuery() noexcept
{
    parsing::JsonDocument schema;
    parsing::JsonDocument world;
    parsing::JsonDocument bindings;
    parsing::ParseError parseError;
    WorldQuery query;
    query.Capacity = 2;
    query.Enabled = WorldQueryEnabled::Enabled;
    if (schema.Read(SCHEMA, parseError) != parsing::ParseStatus::Ok ||
        bindings.Read(R"({"lights":["b","a","b"],"wrong":["rig"],"none":[]})", parseError) !=
            parsing::ParseStatus::Ok ||
        query.Component.Set("lamp") == false || query.Tag.Set("Group.Key") == false ||
        query.Kind.Set("spot") == false || query.Collection.Set("lights") == false)
    {
        return false;
    }
    WorldQueryResult publication;
    IdentityRecordError error;
    const auto resolve = [&]() noexcept {
        return ResolveWorldQuery(world.Root(), schema.Root(), query, publication, error);
    };
    using Result = IdentityRecordStatus;
    if (world.Read(ORIGINAL, parseError) != parsing::ParseStatus::Ok || resolve() != Result::Success ||
        publication.Members.GetSize() != 2 || publication.Members[0].Key.View() != "a" ||
        publication.Members[1].Key.View() != "b")
    {
        return false;
    }
    const ludus::content::Digest membership = publication.MembershipRevision;
    const ludus::content::Digest first = publication.Members[0].FieldRevision;
    const ludus::content::Digest second = publication.Members[1].FieldRevision;
    query.Source = WorldQuerySource::Collection;
    query.Bindings = bindings.Root();
    if (world.Read(MOVED, parseError) != parsing::ParseStatus::Ok || resolve() != Result::Success ||
        membership != publication.MembershipRevision || first == publication.Members[0].FieldRevision ||
        second != publication.Members[1].FieldRevision)
    {
        return false;
    }
    query.Cardinality = WorldQueryCardinality::ExactlyOne;
    if (resolve() != Result::Limit || publication.Members.GetSize() != 2 ||
        world.Read(DETACHED, parseError) != parsing::ParseStatus::Ok || resolve() != Result::Success ||
        membership == publication.MembershipRevision || publication.Members.GetSize() != 1 ||
        second != publication.Members[0].FieldRevision)
    {
        return false;
    }
    query.Source = WorldQuerySource::Entities;
    query.Bindings = bindings.Root().Get("wrong");
    if (resolve() != Result::Unsupported)
    {
        return false;
    }
    query.Bindings = bindings.Root().Get("lights");
    query.Cardinality = WorldQueryCardinality::Array;
    if (world.Read(RECREATED, parseError) != parsing::ParseStatus::Ok || resolve() != Result::UnresolvedReference ||
        error.Message.View().find("Rebind") == std::string_view::npos || publication.Members.GetSize() != 1)
    {
        return false;
    }
    // Undo restores the authored keys and values, independent of the preceding failed binding.
    if (world.Read(ORIGINAL, parseError) != parsing::ParseStatus::Ok || resolve() != Result::Success ||
        membership != publication.MembershipRevision || first != publication.Members[0].FieldRevision)
    {
        return false;
    }
    query.Capacity = 1;
    if (resolve() != Result::Limit || publication.Members.GetSize() != 2)
    {
        return false;
    }
    query.Enabled = WorldQueryEnabled::Disabled;
    if (resolve() != Result::Success || publication.Members.GetSize() != 0)
    {
        return false;
    }
    query.Enabled = WorldQueryEnabled::Any;
    if (query.Kind.Set("point") == false || resolve() != Result::Success || publication.Members.GetSize() != 0)
    {
        return false;
    }
    query.Cardinality = WorldQueryCardinality::ExactlyOne;
    if (resolve() != Result::UnresolvedReference)
    {
        return false;
    }
    query.Source = WorldQuerySource::Collection;
    query.Bindings = bindings.Root();
    query.Cardinality = WorldQueryCardinality::Array;
    return query.Collection.Set("missing") == true && resolve() == Result::UnresolvedReference &&
           query.Collection.Set("none") == true && resolve() == Result::Success && query.Kind.Set("invalid") == true &&
           resolve() == Result::Unsupported;
}

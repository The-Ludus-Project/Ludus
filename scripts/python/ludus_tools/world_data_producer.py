"""Generate a typed World Data adapter for the render callback worker and static executor."""
import argparse
import hashlib
from pathlib import Path
import re

from . import render_callbacks as callbacks, render_graph_build as build, render_variables
from .errors import ToolingError

SCALARS = {"Float32", "Float64", "Int32", "UInt32"}
POSES = {"PositionWorld", "AxisXWorld", "AxisYWorld", "AxisZWorld"}
MAX_FIELDS = 32
MAX_LANES = 4
COUNT_BYTES = 4
DIGEST_BYTES = 64
ELEMENT_BYTES = 2 * COUNT_BYTES


def check(condition, repair):
    if not condition:
        raise ToolingError("WorldDataProducer", repair)


def identifier(value):
    return isinstance(value, str) and re.fullmatch("[A-Za-z][A-Za-z0-9_]*", value) and "__" not in value and (
        value not in callbacks.RESERVED | {"Input", "Output", "Writer", "Element", "Self", "Codec"})


def fields(rows, reads):
    check(isinstance(rows, list) and 1 <= len(rows) <= MAX_FIELDS, "Declare 1 to 32 fields in each list.")
    names = set()
    stride = 0
    allowed = {"name", "type", "lanes", "space", "unit"}
    if reads:
        allowed |= {"kind", "component", "property", "entity"}
    for row in rows:
        check(isinstance(row, dict) and row.keys() <= allowed,
              "Use only declared World columns. Reading producer results would allow feedback cycles.")
        name = row.get("name")
        check(identifier(name) and name not in names, "Use unique C++ field names.")
        names.add(name)
        lanes = row.get("lanes", 1)
        scalar = row.get("type")
        check(isinstance(scalar, str) and scalar in SCALARS and type(lanes) is int and 1 <= lanes <= MAX_LANES,
              f"{name} needs one to four Float32, Float64, Int32 or UInt32 lanes.")
        stride += lanes * (8 if scalar == "Float64" else 4)
        for key in ("space", "unit", "component", "property", "entity"):
            text = row.get(key, "")
            check(isinstance(text, str) and "\0" not in text and len(text.encode()) <= 128,
                  f"Use at most 128 UTF-8 bytes without NUL in {name}.{key}.")
        if reads:
            kind = row.get("kind")
            if kind == "Property":
                check(row.get("component") and row.get("property"), f"Name the component and property for {name}.")
            else:
                check(isinstance(kind, str) and kind in POSES and not ({"component", "property"} & row.keys()),
                      f"Read a World property or pose for {name}. Producer feedback is forbidden.")
                check(lanes == 3 and scalar.startswith("Float") and row.get("space") == "World"
                      and row.get("unit", "") == ("m" if kind == "PositionWorld" else ""),
                      f"Use three floating World lanes for {name}, with metres (m) for positions only.")
    return stride


def schema(field):
    name, unit, space = (callbacks._text(field.get(key, "")) for key in ("name", "unit", "space"))
    return f'{{{name}, staging::HostType::{field["type"]}, {field.get("lanes", 1)}, {unit}, {space}}}'


def column(field):
    source = ", ".join(callbacks._text(field.get(key, "")) for key in ("component", "property", "entity"))
    return f'{{{schema(field)}, data::WorldDataColumnKind::{field["kind"]}, {source}}}'


def record(name, rows):
    lines = [f"struct {name} final", "{"]
    for lanes in sorted({row.get("lanes", 1) for row in rows} - {1}):
        check(all(row["name"] != f"LANES_{lanes}" for row in rows), f"Rename the field LANES_{lanes}.")
        lines.append(f"    static constexpr usize LANES_{lanes} = {lanes};")
    for row in rows:
        scalar = "ludus::foundation::" + row["type"].lower()
        if row.get("lanes", 1) > 1:
            scalar = f'StaticArray<{scalar}, LANES_{row["lanes"]}>'
        lines.append(f'    {scalar} {row["name"]}{{}};')
    return "\n".join([*lines, *callbacks._visitor([row["name"] for row in rows]), "};"])


def generate(spec, source):
    check(isinstance(spec, dict) and spec.keys() == {
        "version", "name", "mode", "input_capacity", "output_capacity", "reads", "outputs"
    } and type(spec["version"]) is int and spec["version"] == 1,
          "Supply version 1, name, mode, input_capacity, output_capacity, reads and outputs only.")
    name = spec["name"]
    check(identifier(name), "Give the producer a C++ identifier.")
    inputs, outputs = spec["input_capacity"], spec["output_capacity"]
    collection = spec["mode"] == "Collection"
    check(type(inputs) is int and type(outputs) is int and min(inputs, outputs) > 0 and
          (collection or (spec["mode"] == "Record" and inputs == outputs)),
          "Choose Collection with positive capacities or Record with equal positive capacities.")
    reads, writes = spec["reads"], spec["outputs"]
    input_bytes = DIGEST_BYTES + COUNT_BYTES + inputs * fields(reads, True)
    output_bytes = COUNT_BYTES + outputs * (fields(writes, False) + (ELEMENT_BYTES if collection else 0))
    check(max(input_bytes, output_bytes) <= render_variables.MAX_CATALOG_BYTES,
          f"Reduce the {input_bytes} input or {output_bytes} output bytes to fit each callback frame.")
    digest = hashlib.sha256(b"WorldData-v1\0" + build.encoded(spec) + source).hexdigest()
    columns = ",\n    ".join(map(column, reads))
    results = ",\n    ".join(map(schema, writes))
    arguments = "BorrowedView<const Input> inputs" if collection else "const Input& input"
    element = "Element" if collection else "Output"
    emit = "uint32 source, uint32 local, " if collection else ""
    assignment = "Element{source, local, value}" if collection else "value"
    identity = """
struct Element final
{
    uint32 Source = 0;
    uint32 Local = 0;
    Output Value{};
""" + "\n".join(callbacks._visitor(["Source", "Local", "Value"])) + "\n};" if collection else ""
    header = f"""#pragma once
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_callbacks/session.hpp>
#include <ludus/runtime/world_data/session.hpp>

namespace ludus_world::{name}
{{
namespace data = ludus::runtime::world_data;
namespace staging = ludus::runtime::render_script_staging;
namespace callbacks = ludus::runtime::render_callbacks;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;
inline constexpr usize INPUT_CAPACITY = {inputs};
inline constexpr usize OUTPUT_CAPACITY = {outputs};
inline constexpr usize COLUMN_COUNT = {len(reads)};
inline constexpr usize OUTPUT_COUNT = {len(writes)};
inline constexpr StaticArray<data::WorldDataColumn, COLUMN_COUNT> COLUMNS{{{{
    {columns}
}}}};
inline constexpr StaticArray<staging::WorldRecordInput, OUTPUT_COUNT> OUTPUTS{{{{
    {results}
}}}};
inline constexpr data::WorldDataProducer PRODUCER{{
    "{digest}", data::ExtractionMode::{spec["mode"]}, INPUT_CAPACITY, OUTPUT_CAPACITY, COLUMNS, OUTPUTS
}};

{record("Input", reads)}
{record("Output", writes)}
{identity}
using Results = ludus::runtime::variables::Sequence<{element}, OUTPUT_CAPACITY>;
class Writer final
{{
public:
    explicit Writer(Results& outResults) noexcept : mResults(outResults) {{}}
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    [[nodiscard]] bool Emit({emit}const Output& value) noexcept
    {{
        if (mResults.Count >= OUTPUT_CAPACITY)
        {{
            mHasFailed = true;
            return false;
        }}
        mResults.Elements[mResults.Count++] = {assignment};
        return true;
    }}
    [[nodiscard]] LUDUS_INLINE bool HasFailed() const noexcept {{ return mHasFailed; }}
private:
    Results& mResults;
    bool mHasFailed = false;
}};

[[nodiscard]] callbacks::Status Evaluate({arguments}, Writer& inoutWriter) noexcept;
[[nodiscard]] const callbacks::Registry& GetRegistry() noexcept;
}}
"""
    call = """    const callbacks::Status status = Evaluate({snapshot.Elements.GetData(), snapshot.Count}, writer);
    if (status.Code != callbacks::Outcome::Ready)
    {
        return status;
    }""" if collection else """    for (uint32 i = 0; i < snapshot.Count; ++i)
    {
        const callbacks::Status status = Evaluate(snapshot.Elements[i], writer);
        if (status.Code != callbacks::Outcome::Ready)
        {
            return status;
        }
        if (results.Count != i + 1)
        {
            return callbacks::Fail(callbacks::Outcome::Failed, "Emit exactly one record for this match.");
        }
    }"""
    registry = f"""#include <ludus_world/{name}.hpp>

namespace ludus_world::{name}
{{
namespace
{{
callbacks::Status Invoke(const callbacks::Event&, BorrowedView<const uint8> inputs,
                         BorrowedView<uint8> outOutputs, callbacks::Trace&) noexcept
{{
    callbacks::ValueReader reader(inputs);
    for (const char byte : PRODUCER.Digest)
    {{
        uint8 actual = 0;
        if (reader.Transfer(actual) == false || actual != static_cast<uint8>(byte))
        {{
            return callbacks::Fail(callbacks::Outcome::InvalidInput, "Rebuild and reload this World Data producer.");
        }}
    }}
    ludus::runtime::variables::Sequence<Input, INPUT_CAPACITY> snapshot;
    if (reader.Transfer(snapshot) == false || reader.IsComplete() == false)
    {{
        return callbacks::Fail(callbacks::Outcome::InvalidInput, "Supply a finite, bounded World snapshot.");
    }}
    Results results;
    Writer writer(results);
{call}
    callbacks::ValueWriter encoded(outOutputs);
    if (writer.HasFailed() == true || encoded.Transfer(results) == false || encoded.IsComplete() == false)
    {{
        return callbacks::Fail(callbacks::Outcome::Failed, "Emit finite records within the declared capacity.");
    }}
    return callbacks::Succeed();
}}
}}
const callbacks::Registry& GetRegistry() noexcept
{{
    static constexpr callbacks::RegistryEntry ENTRY{{{input_bytes}, {output_bytes}, Invoke}};
    static constexpr callbacks::Registry REGISTRY{{PRODUCER.Digest.data(), {{&ENTRY, 1}}}};
    return REGISTRY;
}}
}}
"""
    worker = f"""#include <ludus_world/{name}.hpp>
int main()
{{
    return ludus::runtime::render_callbacks::RunWorker(ludus_world::{name}::GetRegistry());
}}
"""
    return {f"include/ludus_world/{name}.hpp": header, "registry.cpp": registry, "worker.cpp": worker}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("schema", type=Path)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        spec = build.document(build.read(args.schema), str(args.schema))
        for path, text in generate(spec, build.read(args.source, render_variables.MAX_SOURCE_BYTES)).items():
            file = args.output / path
            file.parent.mkdir(parents=True, exist_ok=True)
            if not file.exists() or file.read_bytes() != text.encode():
                file.write_bytes(text.encode())
    except (ToolingError, OSError, UnicodeError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()

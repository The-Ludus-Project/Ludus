#include "internal/world_demo_support.h"

#include "internal/world_document.h"

namespace ludus::editor
{
namespace
{
const WorldDemoSupport* gWorldDemoSupportOrNull = nullptr;
} // namespace

QString GetWorldDemoSchemaId()
{
    return QStringLiteral("ludus.world-demo.v1");
}

bool HasWorldDemoSchema(const WorldDocument& document) noexcept
{
    return document.Schema().value(QStringLiteral("id")) == QJsonValue(GetWorldDemoSchemaId());
}

QString DescribeWorldDemoUnavailableReason()
{
    return QStringLiteral("This is a World-demo World, and this Editor was built without the World Demo sample.");
}

QString DescribeWorldDemoRepair()
{
    return QStringLiteral("Open it in an Editor configured with -DLUDUS_EDITOR_WORLD_DEMO=ON, or create an ordinary "
                          "World for the project.");
}

QString DescribeWorldDemoUnavailable()
{
    return DescribeWorldDemoUnavailableReason() + QLatin1Char(' ') + DescribeWorldDemoRepair();
}

void SetWorldDemoSupport(const WorldDemoSupport* supportOrNull) noexcept
{
    gWorldDemoSupportOrNull = supportOrNull;
}

const WorldDemoSupport* GetWorldDemoSupportOrNull() noexcept
{
    return gWorldDemoSupportOrNull;
}
} // namespace ludus::editor

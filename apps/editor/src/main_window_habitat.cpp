// Tools > Wildlife Habitat: connects the habitat dialog to the terrains of the open World.
#include "internal/controller.h"
#include "internal/habitat_workflow.h"
#include "internal/main_window.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_workspace.h"

#include <QFileInfo>

namespace ludus::editor
{
void MainWindow::openWildlifeHabitat()
{
    const QString projectRoot = QFileInfo(Controller_->State().DescriptorPath).absolutePath();
    const auto isProjectOpen = // ludus-style: inferred-type: closure
        [this, projectRoot]() { return QFileInfo(Controller_->State().DescriptorPath).absolutePath() == projectRoot; };
    HabitatTerrainSource terrains;
    terrains.ListTerrains = [this, isProjectOpen]() {
        QList<HabitatTerrainChoice> choices;
        // The dialog outlives a project switch; another project's World is not its terrain.
        if (isProjectOpen() == true)
        {
            for (const WorldClimateTerrain& terrain : ListClimateTerrains(World_->Document()))
            {
                choices.append({ .Key = terrain.Key, .Name = terrain.ChoiceName });
            }
        }
        return choices;
    };
    terrains.TryBuildFields =
        [this](const QString& key, content::procedural::EnvironmentFieldSet& outFields, QString& outError) {
            return TryBuildClimateTerrainFields(World_->Document(), key, true, outFields, outError);
        };
    OpenHabitatWorkflow(*this, projectRoot, foundation::Move(terrains));
}
} // namespace ludus::editor

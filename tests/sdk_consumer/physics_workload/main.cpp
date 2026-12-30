#include "workload.h"

#include <ludus/physics/rigid/checkpoint.h>

bool ExerciseInstalledRigid() noexcept;
bool ExerciseInstalledRigidQualification() noexcept;
bool ExerciseInstalledRigidReplay() noexcept;

int main()
{
    using namespace ludus::workload;
    std::cout << "P5 compiler=" << __clang_version__ << " workers=1 solver=" << rigid::RIGID_SOLVER_REVISION
              << " dt=" << TICK << " substeps=" << rigid::DEFAULT_SUBSTEP_COUNT << " ranks=50/95/99/max\n";
    const bool hasMeshParity = CheckMeshes();
    const bool hasPairParity = CheckMotion();
    const bool hasTickParity = CheckDynamics();
    const bool hasControls = ExerciseInstalledRigid() == true && ExerciseInstalledRigidQualification() == true &&
                             ExerciseInstalledRigidReplay() == true;
    std::cout << "P5 mesh=" << hasMeshParity << " motion=" << hasPairParity << " dynamics=" << hasTickParity
              << " controls=" << hasControls << '\n';
    return hasMeshParity == true && hasPairParity == true && hasTickParity == true && hasControls == true ? 0 : 1;
}

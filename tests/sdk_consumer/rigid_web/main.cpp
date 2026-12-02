// The installed PhysicsRigid SDK under Emscripten (physics gate P2.7): the native consumer's rigid corpus, its
// analytic qualification fixtures, the replay scene and the guide's runnable example, stepped headlessly in Node. The
// exit status matches the native consumer's codes for the same checks.

bool ExerciseInstalledRigid() noexcept;
bool ExerciseInstalledRigidQualification() noexcept;
bool ExerciseInstalledRigidReplay() noexcept;
bool ExerciseInstalledRigidExample() noexcept;

int main()
{
    if (ExerciseInstalledRigid() == false)
    {
        return 110;
    }
    if (ExerciseInstalledRigidQualification() == false)
    {
        return 113;
    }
    if (ExerciseInstalledRigidReplay() == false)
    {
        return 114;
    }
    if (ExerciseInstalledRigidExample() == false)
    {
        return 115;
    }
    return 0;
}

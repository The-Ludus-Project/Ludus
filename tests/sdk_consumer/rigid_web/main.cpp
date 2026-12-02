// The installed PhysicsRigid SDK under Emscripten (physics gate P2.7): the native consumer's rigid corpus, its
// analytic qualification fixtures and the replay scene, stepped headlessly in Node. The exit status matches the
// native consumer's codes for the same checks.

bool ExerciseInstalledRigid() noexcept;
bool ExerciseInstalledRigidQualification() noexcept;
bool ExerciseInstalledRigidReplay() noexcept;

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
    return 0;
}

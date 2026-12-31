// The graph linker binds both masks together. Keep standalone kernels and legacy provider lists unchanged.
uint GetSceneCollectionRepresentations(uint admitted, bool isVisibility)
{
#if defined(LUDUS_SCENE_SURFACE_COLLECTION) && defined(LUDUS_SCENE_BLOCKER_COLLECTION)
    return admitted & (isVisibility == true ? LUDUS_SCENE_BLOCKER_COLLECTION : LUDUS_SCENE_SURFACE_COLLECTION);
#else
    return admitted;
#endif
}

/// The v2 exact-distance order: the lower GetSceneTriangleTieKey wins, then the lower packed index.
struct SceneStableTieOrder : IBvhTieOrder
{
    bool IsBefore(uint candidate, uint chosen)
    {
        if (chosen == SCENE_INVALID_INDEX)
            return true;
        uint4 candidateKey = GetSceneTriangleTieKey(candidate);
        uint4 chosenKey = GetSceneTriangleTieKey(chosen);
        for (uint i = 0; i < SCENE_TIE_KEY_WORDS; ++i)
        {
            if (candidateKey[i] != chosenKey[i])
                return candidateKey[i] < chosenKey[i];
        }
        return candidate < chosen;
    }
};
static

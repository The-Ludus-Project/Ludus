void ShadeClosest(SceneContext scene, SurfaceHit hit, inout RayQueryContext queries, inout ScenePayload payload)
{
    // The accepted triangle selects its own packed material record, even when the
    // native intersector visited an alpha-rejected triangle with a different record.
    payload.Radiance =
        EvaluateMaterial(scene, hit).BaseColor + EvaluateEmission(scene, hit, -hit.IncomingRay.DirectionWorld);
    payload.Sentinel += 1;
    payload.ClosestCalls += 1;
}

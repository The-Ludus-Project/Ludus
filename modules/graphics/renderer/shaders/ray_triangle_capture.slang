// Per-invocation capture state belongs to the ray wrapper.
void CountRejectedTriangle()
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    rayPathRejected += 1;
#endif
}

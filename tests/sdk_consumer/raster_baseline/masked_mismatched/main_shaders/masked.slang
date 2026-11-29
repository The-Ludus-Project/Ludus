// Negative control for the masked baseline: this file replaces masked/main_shaders/masked.slang in the
// editor_masked_mismatched_baseline package. Its visibility producer keeps fragments only from
// COVERAGE_MISMATCH_METRES right of the authored coverage boundary in masked/main_shaders/coverage.slang, while
// the forward control still applies the authored coverage. Its labels and resolve must differ from the prediction
// by exactly the columns between the two boundaries, and the image comparison has to report them.
static const float COVERAGE_MISMATCH_METRES = 0.25;

// The visibility and depth-only paths share this coverage, as the cooker requires of one producer.
void ApplyMismatchedCoverage(RasterVarying value)
{
    if (value.PositionMesh.x < mask.Threshold + COVERAGE_MISMATCH_METRES)
    {
        discard;
    }
}

float4 WriteMaskedVisibility(RasterVarying input)
{
    ApplyMismatchedCoverage(input);
    return EncodeVisibility(uint(round(input.DrawInstance.y)), GetRasterPrimitiveIndex(input.Primitive));
}

void WriteMaskedDepth(RasterVarying value)
{
    ApplyMismatchedCoverage(value);
}
